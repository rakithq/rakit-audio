// Tests of the desktop streams, with real files and their real read thread.
#include "core/stream_ring.hpp"
#include "golden_audio.hpp"
#include "golden_wav.hpp"
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_audio_desktop.h"
#include "rakit_test.hpp"
#include "temporary_folder.hpp"
#include "test_host.hpp"
#include "wav_bytes.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <ios>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <winioctl.h>
#else
#include <sys/stat.h>
#endif

using rakit::test::TemporaryFolder;
using rakit::test::TestHost;

namespace {

// A desktop file interface and streams with one root folder, destroyed at the
// end of the test.
class DesktopStreams {
  public:
    explicit DesktopStreams(const std::string& root) {
        if (rkau_desktop_files_create(root.data(), root.size(), &files_) == RKAU_OK &&
            rkau_desktop_streams_create(files_, &streams_) == RKAU_OK) {
            rkau_desktop_streams_get_interface(streams_, &interface_);
        }
    }
    ~DesktopStreams() {
        rkau_desktop_streams_destroy(streams_);
        rkau_desktop_files_destroy(files_);
    }
    DesktopStreams(const DesktopStreams&) = delete;
    DesktopStreams& operator=(const DesktopStreams&) = delete;
    DesktopStreams(DesktopStreams&&) = delete;
    DesktopStreams& operator=(DesktopStreams&&) = delete;

    [[nodiscard]] bool ok() const noexcept { return interface_.open != nullptr; }
    [[nodiscard]] rkau_desktop_files* files() const noexcept { return files_; }
    [[nodiscard]] rkau_desktop_streams* get() const noexcept { return streams_; }
    [[nodiscard]] const rkau_stream_interface& interface() const noexcept { return interface_; }

  private:
    rkau_desktop_files* files_ = nullptr;
    rkau_desktop_streams* streams_ = nullptr;
    rkau_stream_interface interface_{};
};

// A file that is open through a stream interface, closed at the end of the
// test.
class OpenStream {
  public:
    OpenStream(const rkau_stream_interface& streams, std::string_view path)
        : streams_(streams),
          result_(streams.open(streams.user_data, path.data(), path.size(), &stream_, &size_)) {}
    ~OpenStream() {
        if (result_ == RKAU_OK) {
            streams_.close(streams_.user_data, stream_);
        }
    }
    OpenStream(const OpenStream&) = delete;
    OpenStream& operator=(const OpenStream&) = delete;
    OpenStream(OpenStream&&) = delete;
    OpenStream& operator=(OpenStream&&) = delete;

    [[nodiscard]] rkau_result result() const noexcept { return result_; }
    [[nodiscard]] std::uint64_t size() const noexcept { return size_; }
    [[nodiscard]] void* get() const noexcept { return stream_; }
    [[nodiscard]] const rkau_stream_interface& streams() const noexcept { return streams_; }

  private:
    rkau_stream_interface streams_;
    void* stream_ = nullptr;
    std::uint64_t size_ = 99;
    rkau_result result_;
};

// A request of the test, as a context makes it: one block of a stream ring.
class Request {
  public:
    // Asks for a read. Gives the result of the read call.
    rkau_result send(const OpenStream& stream, std::uint64_t offset, void* buffer,
                     std::size_t size) {
        state_.store(rakit::audio::block_state::requested);
        return stream.streams().read(stream.streams().user_data, stream.get(), offset, buffer, size,
                                     reinterpret_cast<rkau_stream_request*>(&state_));
    }
    [[nodiscard]] bool pending() const { return phase() == rakit::audio::block_state::requested; }
    // Waits until the read is complete. Gives false when that takes longer
    // than any machine needs.
    [[nodiscard]] bool wait() const {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (pending()) {
            if (std::chrono::steady_clock::now() > end) {
                return false;
            }
            std::this_thread::yield();
        }
        return true;
    }
    // Waits, and gives true when the read failed or when it read all bytes.
    [[nodiscard]] bool failed() const {
        return wait() && phase() == rakit::audio::block_state::failed;
    }
    [[nodiscard]] bool done(std::size_t size) const {
        return wait() && state_.load() == (rakit::audio::block_state::done | size);
    }

  private:
    [[nodiscard]] std::uint64_t phase() const {
        return state_.load() & rakit::audio::block_state::phase_mask;
    }
    std::atomic<std::uint64_t> state_{rakit::audio::block_state::empty};
};

// The bytes that one read gives, or no bytes when it fails.
std::string read_bytes(const OpenStream& stream, std::uint64_t offset, std::size_t size) {
    std::string bytes(size, '\0');
    Request request;
    if (request.send(stream, offset, bytes.data(), size) != RKAU_OK || !request.done(size)) {
        return {};
    }
    return bytes;
}

// `size` bytes that are different in each place of a block.
std::string pattern(std::size_t size) {
    std::string bytes(size, '\0');
    for (std::size_t index = 0; index < size; ++index) {
        bytes[index] = static_cast<char>((index * 7) + (index / 251));
    }
    return bytes;
}

// One second of a stereo tone whose pitch goes up.
std::string sweep_wav() {
    std::vector<double> samples;
    for (int frame = 0; frame < 48000; ++frame) {
        const double time = frame / 48000.0;
        samples.push_back(0.5 * std::sin(time * (1000.0 + (4000.0 * time))));
        samples.push_back(0.4 * std::sin(time * (1500.0 + (3000.0 * time))));
    }
    return rakit::test::make_wav({.channel_count = 2}, samples);
}

// A context that reads all its files from a folder on the disk, with the
// events "stream", "loop" and "memory" of one sound file.
class DiskHost {
  public:
    DiskHost(const TemporaryFolder& folder, const std::string& sound) : streams(folder.path()) {
        std::ignore = folder.write(u8"fence.bin", "x");
        std::ignore = folder.write(u8"events.toml",
                                   "[events.stream]\nsounds = ['" + sound +
                                       "']\nload = 'stream'\n[events.loop]\nsounds = ['" + sound +
                                       "']\nload = 'stream'\nloop = true\n[events.memory]\n" +
                                       "sounds = ['" + sound + "']\nload = 'compressed'\n");
        desc = host.context_desc();
        rkau_desktop_files_get_interface(streams.files(), &desc.files);
        desc.streams = streams.interface();
        // Small blocks, so that a sound needs many reads at many offsets.
        desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    }
    ~DiskHost() {
        rkau_desktop_streams_stop(streams.get());
        CHECK(rkau_context_destroy(context) == RKAU_OK);
        CHECK(host.allocator.live_allocations() == 0);
    }
    DiskHost(const DiskHost&) = delete;
    DiskHost& operator=(const DiskHost&) = delete;
    DiskHost(DiskHost&&) = delete;
    DiskHost& operator=(DiskHost&&) = delete;

    bool start() {
        return streams.ok() && rkau_context_create(&desc, &context) == RKAU_OK &&
               rkau_event_file_load(context, "events.toml", 11) == RKAU_OK;
    }

    rkau_result play(std::string_view name) {
        rkau_event_id event = 0;
        rkau_event_find(context, name.data(), name.size(), &event);
        return rkau_event_play(context, event, &instance);
    }

    // Updates, then waits until the reads that the update asked for are
    // complete: the thread does the reads in order, so they are complete when
    // a later read is.
    void update_and_read() const {
        rkau_context_update(context, 0.0F);
        const OpenStream fence(streams.interface(), "fence.bin");
        CHECK(read_bytes(fence, 0, 1) == "x");
    }

    // Plays an event, and gives its first `frames` frames.
    std::vector<float> render(std::string_view name, std::size_t frames) {
        CHECK(play(name) == RKAU_OK);
        // A stream starts some updates after the play, when it knows its file.
        for (int round = 0; round < 8; ++round) {
            update_and_read();
        }
        std::vector<float> samples;
        std::vector<float> block(std::size_t{256} * 2);
        while (samples.size() < frames * 2) {
            rkau_context_render(context, block.data(), 256);
            samples.insert(samples.end(), block.begin(), block.end());
            update_and_read();
        }
        return samples;
    }

    [[nodiscard]] std::uint64_t underruns() const {
        rkau_debug_counters counters{};
        counters.struct_size = sizeof(counters);
        CHECK(rkau_debug_get_counters(context, &counters) == RKAU_OK);
        return counters.stream_underruns;
    }

    TestHost host;
    DesktopStreams streams;
    rkau_context_desc desc{};
    rkau_context* context = nullptr;
    // The last play.
    rkau_instance instance = 0;
};

// Checks that an event with the load mode stream plays the same frames as one
// with the load mode compressed, in two contexts.
void check_same_sound(const TemporaryFolder& folder, const std::string& sound) {
    std::vector<float> streamed;
    std::vector<float> compressed;
    {
        DiskHost disk(folder, sound);
        REQUIRE(disk.start());
        streamed = disk.render("stream", 50000);
        CHECK(disk.underruns() == 0);
        CHECK(disk.host.diagnostics.text().empty());
    }
    {
        DiskHost disk(folder, sound);
        REQUIRE(disk.start());
        compressed = disk.render("memory", 50000);
        CHECK(disk.host.diagnostics.text().empty());
    }
    CHECK(rakit::test::peak(streamed) > 0.1F);
    CHECK(rakit::test::max_difference(streamed, compressed) <= 1e-5F);
}

// Lets the file at `path` have parts with no space on the disk. The other
// systems do this for each file.
bool make_sparse(const std::string& path) {
#ifdef _WIN32
    HANDLE file = CreateFileW(rakit::test::utf8_path(path).c_str(), GENERIC_WRITE, 0, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD ignored = 0;
    const BOOL done =
        DeviceIoControl(file, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &ignored, nullptr);
    CloseHandle(file);
    return done != 0;
#else
    return !path.empty();
#endif
}

} // namespace

TEST_CASE("desktop streams play a WAV file from the disk with the frames of the compressed sound") {
    const TemporaryFolder folder("streams_wav");
    std::ignore = folder.write(u8"music.wav", sweep_wav());
    check_same_sound(folder, "music.wav");
}

TEST_CASE("desktop streams play an Ogg Vorbis file from the disk like the compressed sound") {
    if ((rkau_get_build_options() & RKAU_BUILD_OPTION_VORBIS) == 0) {
        return;
    }
    const TemporaryFolder folder("streams_ogg");
    const std::string sweep = rakit::test::golden_bytes("input_vorbis_sweep_mono.ogg");
    REQUIRE(!sweep.empty());
    std::ignore = folder.write(u8"music.ogg", sweep);
    check_same_sound(folder, "music.ogg");
}

TEST_CASE("desktop streams play a file whose folder and name have characters outside ASCII") {
    const TemporaryFolder folder("streams_unicode");
    std::error_code ignored;
    std::filesystem::create_directories(
        rakit::test::utf8_path(folder.path()) / std::u8string_view(u8"suara-é音"), ignored);
    std::ignore = folder.write(u8"suara-é音/müzik.wav", sweep_wav());
    check_same_sound(folder, "suara-\xc3\xa9\xe9\x9f\xb3/m\xc3\xbczik.wav");
}

TEST_CASE("desktop streams open relative and absolute paths and tell the size") {
    const TemporaryFolder folder("streams_paths");
    std::error_code ignored;
    std::filesystem::create_directories(rakit::test::utf8_path(folder.path()) / "sub", ignored);
    const std::string absolute = folder.write(u8"sub/a.bin", "absolute or relative");
    std::ignore = folder.write(u8"empty.bin", "");
    const DesktopStreams streams(folder.path());
    REQUIRE(streams.ok());
    for (const std::string& path : {std::string("sub/a.bin"), absolute}) {
        const OpenStream stream(streams.interface(), path);
        CHECK(stream.result() == RKAU_OK);
        CHECK(stream.size() == 20);
        CHECK(read_bytes(stream, 0, 20) == "absolute or relative");
    }
    const OpenStream empty(streams.interface(), "empty.bin");
    CHECK(empty.result() == RKAU_OK);
    CHECK(empty.size() == 0);
}

TEST_CASE("desktop streams do not open a missing file, a folder, a device or a bad path") {
    const TemporaryFolder folder("streams_missing");
    std::error_code ignored;
    std::filesystem::create_directories(rakit::test::utf8_path(folder.path()) / "sub", ignored);
    std::vector<std::string> paths{"missing.wav", "sub", "", std::string("a\0b", 3)};
#ifdef _WIN32
    paths.emplace_back(R"(\\.\NUL)");
#else
    // The open of a pipe with no writer must not wait.
    const std::string pipe = folder.path() + "/pipe";
    REQUIRE(mkfifo(pipe.c_str(), 0600) == 0);
    paths.push_back(pipe);
    paths.emplace_back("/dev/null");
#endif
    const DesktopStreams streams(folder.path());
    REQUIRE(streams.ok());
    for (const std::string& path : paths) {
        const OpenStream stream(streams.interface(), path);
        CHECK(stream.result() == RKAU_ERROR_FILE_READ);
        CHECK(stream.get() == nullptr);
        CHECK(stream.size() == 0);
    }
}

TEST_CASE("an event of a missing stream file loads with a warning") {
    const TemporaryFolder folder("streams_no_file");
    DiskHost disk(folder, "missing.wav");
    REQUIRE(disk.start());
    CHECK(disk.host.diagnostics.text().contains("missing.wav"));
}

TEST_CASE("desktop streams read the asked bytes at each offset, of more than one file") {
    const TemporaryFolder folder("streams_offsets");
    const std::string first = pattern(100003);
    const std::string second(first.rbegin(), first.rend());
    std::ignore = folder.write(u8"first.bin", first);
    std::ignore = folder.write(u8"second.bin", second);
    const DesktopStreams streams(folder.path());
    REQUIRE(streams.ok());
    const OpenStream one(streams.interface(), "first.bin");
    const OpenStream two(streams.interface(), "second.bin");
    // Not in the order of the file, and with the other file in between.
    for (const std::size_t offset : {90000U, 0U, 4096U, 1U, 50000U}) {
        CHECK(read_bytes(one, offset, 10003) == first.substr(offset, 10003));
        CHECK(read_bytes(two, offset, 10003) == second.substr(offset, 10003));
    }
    CHECK(read_bytes(one, 0, first.size()) == first);
}

TEST_CASE("desktop streams read a file larger than 4 GiB at the right place") {
    const TemporaryFolder folder("streams_large");
    constexpr std::uint64_t far_offset = (std::uint64_t{1} << 32U) + 5;
    const std::string path = folder.write(u8"large.bin", "0123456789");
    if (!make_sparse(path)) {
        // The file would take all its size on the disk.
        return;
    }
    {
        // Opens for reads and writes, which does not empty the file.
        std::fstream file(rakit::test::utf8_path(path));
        file.seekp(static_cast<std::streamoff>(far_offset));
        file << "far away";
        REQUIRE(file.good());
    }
    const DesktopStreams streams(folder.path());
    REQUIRE(streams.ok());
    const OpenStream stream(streams.interface(), "large.bin");
    CHECK(stream.size() == far_offset + 8);
    CHECK(read_bytes(stream, far_offset, 8) == "far away");
    CHECK(read_bytes(stream, 5, 5) == "56789");
}

TEST_CASE("a read after the end of the file fails, also when the file got shorter after its open") {
    const TemporaryFolder folder("streams_short");
    const std::string path = folder.write(u8"music.bin", pattern(20000));
    const DesktopStreams streams(folder.path());
    REQUIRE(streams.ok());
    const OpenStream stream(streams.interface(), "music.bin");
    std::string buffer(8192, '\0');
    Request request;
    REQUIRE(request.send(stream, 16000, buffer.data(), 8192) == RKAU_OK);
    CHECK(request.failed());

    std::error_code error;
    std::filesystem::resize_file(rakit::test::utf8_path(path), 10000, error);
    REQUIRE(!error);
    REQUIRE(request.send(stream, 8192, buffer.data(), 8192) == RKAU_OK);
    CHECK(request.failed());
    // The part that is still there reads.
    CHECK(read_bytes(stream, 0, 8192) == pattern(8192));
}

TEST_CASE("a sound ends when its file gets shorter while it plays") {
    const TemporaryFolder folder("streams_cut");
    const std::string path = folder.write(u8"music.wav", sweep_wav());
    DiskHost disk(folder, "music.wav");
    REQUIRE(disk.start());
    std::vector<float> samples = disk.render("stream", 1024);
    CHECK(rakit::test::peak(samples) > 0.1F);
    std::error_code error;
    std::filesystem::resize_file(rakit::test::utf8_path(path), 60000, error);
    REQUIRE(!error);
    samples.assign(std::size_t{256} * 2, 0.0F);
    std::uint32_t voices = 1;
    for (int round = 0; round < 400 && voices > 0; ++round) {
        rkau_context_render(disk.context, samples.data(), 256);
        disk.update_and_read();
        REQUIRE(rkau_debug_get_voices(disk.context, nullptr, 0, &voices) == RKAU_OK);
    }
    // 400 blocks are twice the whole file, and the first part of it is the
    // most that can play: the sound ended before the end of the first file.
    CHECK(voices == 0);
}

TEST_CASE("an open stream goes on with the old file when another program replaces it") {
    const TemporaryFolder folder("streams_replace");
    const std::string path = folder.write(u8"music.bin", "the old file");
    const std::string fresh = folder.write(u8"music.tmp", "the new file, with more");
    const DesktopStreams streams(folder.path());
    REQUIRE(streams.ok());
    const OpenStream stream(streams.interface(), "music.bin");
    // In two steps: Windows lets no program move a file over an open one.
    std::error_code error;
    CHECK(std::filesystem::remove(rakit::test::utf8_path(path), error));
    std::filesystem::rename(rakit::test::utf8_path(fresh), rakit::test::utf8_path(path), error);
    CHECK(!error);
    CHECK(read_bytes(stream, 0, 12) == "the old file");
    const OpenStream next(streams.interface(), "music.bin");
    CHECK(read_bytes(next, 0, 12) == "the new file");

    // A program can also write into the open file.
    std::ignore = folder.write(u8"music.bin", "written in place");
    CHECK(read_bytes(next, 0, 16) == "written in place");
}

TEST_CASE("desktop streams with a full queue give a full pool error, then take reads again") {
    const TemporaryFolder folder("streams_full");
    constexpr std::size_t size = std::size_t{1} << 20U;
    std::ignore = folder.write(u8"music.bin", pattern(size));
    const DesktopStreams streams(folder.path());
    REQUIRE(streams.ok());
    const OpenStream stream(streams.interface(), "music.bin");
    // The reads are large, so the test asks for them much faster than the
    // thread does them.
    std::string buffer(size, '\0');
    std::deque<Request> requests;
    rkau_result result = RKAU_OK;
    while (result == RKAU_OK && requests.size() < 4000) {
        result = requests.emplace_back().send(stream, 0, buffer.data(), size);
    }
    CHECK(result == RKAU_ERROR_POOL_FULL);
    CHECK(requests.size() > 256);
    // The context keeps the request that was not taken: nothing completes it.
    Request& refused = requests.back();
    for (std::size_t index = 0; index + 1 < requests.size(); ++index) {
        CHECK(requests[index].done(size));
    }
    CHECK(refused.pending());
    CHECK(refused.send(stream, 0, buffer.data(), size) == RKAU_OK);
    CHECK(refused.done(size));
}

namespace {

// Starts eight streams of the event "stream" and destroys the context at once,
// then stops the streams. `refused` tells if the first destroy was refused
// because of a read that was not complete.
void stop_with_reads(const std::string& folder, bool& refused) {
    const DesktopStreams streams(folder);
    REQUIRE(streams.ok());
    TestHost host;
    rkau_context_desc desc = host.context_desc();
    rkau_desktop_files_get_interface(streams.files(), &desc.files);
    desc.streams = streams.interface();
    desc.stream_block_size = 1U << 19U;
    rkau_context* context = nullptr;
    REQUIRE(rkau_context_create(&desc, &context) == RKAU_OK);
    REQUIRE(rkau_event_file_load(context, "events.toml", 11) == RKAU_OK);
    rkau_event_id event = 0;
    REQUIRE(rkau_event_find(context, "stream", 6, &event) == RKAU_OK);
    for (int play = 0; play < 8; ++play) {
        REQUIRE(rkau_event_play(context, event, nullptr) == RKAU_OK);
    }
    rkau_context_update(context, 0.0F);
    refused = rkau_context_destroy(context) == RKAU_ERROR_INVALID_ARGUMENT;
    CHECK(rkau_desktop_streams_stop(streams.get()) == RKAU_OK);
    if (refused) {
        CHECK(rkau_context_destroy(context) == RKAU_OK);
    }
    CHECK(host.allocator.live_allocations() == 0);
}

} // namespace

TEST_CASE("after a stop of the desktop streams a context with reads can be destroyed") {
    // Large blocks, so that reads wait or run at the destroy. When all of them
    // are already complete, the first destroy succeeds, and the test tries
    // again.
    const TemporaryFolder folder("streams_stop");
    const std::vector<double> samples(std::size_t{48000} * 2 * 10, 0.25);
    std::ignore = folder.write(u8"music.wav", rakit::test::make_wav({.channel_count = 2}, samples));
    std::ignore = folder.write(u8"events.toml", "[events.stream]\nsounds = ['music.wav']\n"
                                                "load = 'stream'\n");
    bool refused = false;
    for (int round = 0; round < 100 && !refused; ++round) {
        stop_with_reads(folder.path(), refused);
    }
    CHECK(refused);
}

TEST_CASE("a looped stream ends after a stop of the desktop streams when no read waits") {
    const TemporaryFolder folder("streams_stop_loop");
    std::ignore = folder.write(u8"music.wav", sweep_wav());
    DiskHost disk(folder, "music.wav");
    REQUIRE(disk.start());
    // All reads of the updates are complete after each round.
    const std::vector<float> samples = disk.render("loop", 1024);
    CHECK(rakit::test::peak(samples) > 0.1F);
    CHECK(rkau_desktop_streams_stop(disk.streams.get()) == RKAU_OK);

    std::vector<float> block(std::size_t{256} * 2);
    std::uint32_t voices = 1;
    // The blocks ahead hold much less than 400 blocks.
    for (int round = 0; round < 400 && voices > 0; ++round) {
        rkau_context_update(disk.context, 0.0F);
        rkau_context_render(disk.context, block.data(), 256);
        REQUIRE(rkau_debug_get_voices(disk.context, nullptr, 0, &voices) == RKAU_OK);
    }
    CHECK(voices == 0);
    rkau_instance_state state = RKAU_INSTANCE_STATE_PLAYING;
    CHECK(rkau_instance_get_state(disk.context, disk.instance, &state) == RKAU_OK);
    CHECK(state == RKAU_INSTANCE_STATE_ENDED);
}

TEST_CASE("desktop streams fail each open and each read after their stop") {
    const TemporaryFolder folder("streams_stopped");
    std::ignore = folder.write(u8"music.bin", "music");
    const DesktopStreams streams(folder.path());
    REQUIRE(streams.ok());
    {
        const OpenStream stream(streams.interface(), "music.bin");
        CHECK(read_bytes(stream, 0, 5) == "music");
        CHECK(rkau_desktop_streams_stop(streams.get()) == RKAU_OK);
        CHECK(rkau_desktop_streams_stop(streams.get()) == RKAU_OK);
        std::string buffer(5, '\0');
        Request request;
        // The read is complete, and failed, when the call returns.
        CHECK(request.send(stream, 0, buffer.data(), 5) == RKAU_OK);
        CHECK(!request.pending());
        CHECK(request.failed());
        CHECK(OpenStream(streams.interface(), "music.bin").result() == RKAU_ERROR_FILE_READ);
        // The close of the stream still works here.
    }
}

TEST_CASE("desktop streams functions reject null arguments and clear their outputs") {
    rkau_desktop_files* files = nullptr;
    REQUIRE(rkau_desktop_files_create(nullptr, 0, &files) == RKAU_OK);
    CHECK(rkau_desktop_streams_create(files, nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    // Any address that is not null.
    auto* streams = reinterpret_cast<rkau_desktop_streams*>(files);
    CHECK(rkau_desktop_streams_create(nullptr, &streams) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(streams == nullptr);
    rkau_stream_interface callbacks{};
    callbacks.user_data = &callbacks;
    CHECK(rkau_desktop_streams_get_interface(nullptr, &callbacks) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(callbacks.user_data == nullptr);
    CHECK(callbacks.open == nullptr);
    CHECK(rkau_desktop_streams_stop(nullptr) == RKAU_OK);
    CHECK(rkau_desktop_streams_destroy(nullptr) == RKAU_OK);
    CHECK(rkau_desktop_files_destroy(files) == RKAU_OK);
}

TEST_CASE("the interface of the desktop streams rejects null arguments") {
    const DesktopStreams streams("");
    REQUIRE(streams.ok());
    CHECK(rkau_desktop_streams_get_interface(streams.get(), nullptr) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    const rkau_stream_interface& callbacks = streams.interface();
    void* user_data = callbacks.user_data;
    void* stream = user_data;
    std::uint64_t size = 99;
    CHECK(callbacks.open(user_data, nullptr, 3, &stream, &size) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(stream == nullptr);
    CHECK(size == 0);
    CHECK(callbacks.open(user_data, "a", 1, nullptr, &size) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(callbacks.open(user_data, "a", 1, &stream, nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    char byte = 0;
    auto* request = reinterpret_cast<rkau_stream_request*>(&size);
    CHECK(callbacks.read(user_data, nullptr, 0, &byte, 1, request) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(callbacks.read(user_data, &size, 0, nullptr, 1, request) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(callbacks.read(user_data, &size, 0, &byte, 1, nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    callbacks.close(user_data, nullptr);
}
