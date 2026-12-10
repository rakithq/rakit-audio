// Tests of the desktop WAV writer, with real files.
#include "golden_wav.hpp"
#include "rakit_audio.h"
#include "rakit_audio_desktop.h"
#include "rakit_test.hpp"
#include "temporary_folder.hpp"
#include "test_host.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#ifdef __linux__
// NOLINTNEXTLINE(modernize-deprecated-headers): SIGXFSZ is POSIX, not in <csignal>.
#include <signal.h>
#include <sys/resource.h>

#include <csignal>
#endif

using rakit::test::matches_golden_wav;
using rakit::test::read_wav;
using rakit::test::TemporaryFolder;
using rakit::test::TestContext;
using rakit::test::TestHost;
using rakit::test::WavAudio;

namespace {

constexpr std::uint32_t sample_rate = 48000;

rkau_result create(const std::string& path, std::uint32_t rate, std::uint32_t channels,
                   rkau_desktop_wav_writer** out_writer) {
    return rkau_desktop_wav_writer_create(path.data(), path.size(), rate, channels, out_writer);
}

// The bytes of a file, or no bytes when it cannot be read.
std::string read_bytes(const std::string& path) {
    return rakit::test::read_file_bytes(path).value_or(std::string());
}

bool exists(const std::string& path) {
    return std::filesystem::exists(std::filesystem::path(std::u8string(path.begin(), path.end())));
}

std::uint32_t u32_at(std::string_view bytes, std::size_t offset) {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        value |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + i]))
                 << (8U * i);
    }
    return value;
}

std::uint32_t u16_at(std::string_view bytes, std::size_t offset) {
    return u32_at(bytes, offset) & 0xFFFFU;
}

// Frames with a different value in each sample.
std::vector<float> ramp(std::size_t samples, float start) {
    std::vector<float> values(samples);
    for (std::size_t i = 0; i < samples; ++i) {
        values[i] = start + (static_cast<float>(i) * 0.001F);
    }
    return values;
}

// The channel count of a file and its expected channel mask.
struct Layout {
    std::uint32_t channels;
    std::uint32_t mask;
};

// Checks the header of a file from the writer, field by field.
void check_header(std::string_view bytes, std::uint32_t rate, Layout layout, std::uint32_t frames) {
    const std::uint32_t data_size = frames * layout.channels * 4;
    // RIFF header (12), fmt chunk (8 + 40), fact chunk (8 + 4), data chunk
    // (8 + data).
    REQUIRE(bytes.size() == 80 + data_size);
    CHECK(bytes.substr(0, 4) == "RIFF");
    CHECK(u32_at(bytes, 4) == bytes.size() - 8);
    CHECK(bytes.substr(8, 8) == "WAVEfmt ");
    CHECK(u32_at(bytes, 16) == 40);
    CHECK(u16_at(bytes, 20) == 0xFFFE);
    CHECK(u16_at(bytes, 22) == layout.channels);
    CHECK(u32_at(bytes, 24) == rate);
    CHECK(u32_at(bytes, 28) == rate * layout.channels * 4);
    CHECK(u16_at(bytes, 32) == layout.channels * 4);
    CHECK(u16_at(bytes, 34) == 32);
    CHECK(u16_at(bytes, 36) == 22);
    CHECK(u16_at(bytes, 38) == 32);
    CHECK(u32_at(bytes, 40) == layout.mask);
    CHECK(bytes.substr(44, 16) ==
          std::string_view("\x03\x00\x00\x00\x00\x00\x10\x00\x80\x00\x00\xAA\x00\x38\x9B\x71", 16));
    CHECK(bytes.substr(60, 4) == "fact");
    CHECK(u32_at(bytes, 64) == 4);
    CHECK(u32_at(bytes, 68) == frames);
    CHECK(bytes.substr(72, 4) == "data");
    CHECK(u32_at(bytes, 76) == data_size);
}

} // namespace

TEST_CASE("wav writer writes frames from more blocks that read back the same") {
    const TemporaryFolder folder("wav_writer_blocks");
    const std::string path = folder.path() + "/out.wav";
    rkau_desktop_wav_writer* writer = nullptr;
    REQUIRE(create(path, sample_rate, 2, &writer) == RKAU_OK);
    REQUIRE(writer != nullptr);
    const std::vector<float> first = ramp(std::size_t{2} * 300, -0.5F);
    const std::vector<float> second = ramp(std::size_t{2} * 5, 0.25F);
    CHECK(rkau_desktop_wav_writer_write(writer, first.data(), 300) == RKAU_OK);
    CHECK(rkau_desktop_wav_writer_write(writer, second.data(), 5) == RKAU_OK);
    CHECK(rkau_desktop_wav_writer_close(writer) == RKAU_OK);

    const std::optional<WavAudio> audio = read_wav(path);
    REQUIRE(audio.has_value());
    CHECK(audio->sample_rate == sample_rate);
    CHECK(audio->channel_count == 2);
    std::vector<float> expected = first;
    expected.insert(expected.end(), second.begin(), second.end());
    CHECK(audio->samples == expected);
}

TEST_CASE("wav writer writes the extensible float header with the sizes and channel mask") {
    // Stereo: FL FR. 5.1: FL FR FC LFE BL BR. 7.1: 5.1 and SL SR.
    for (const Layout layout : {
             Layout{.channels = 2, .mask = 0x3},
             Layout{.channels = 6, .mask = 0x3F},
             Layout{.channels = 8, .mask = 0x63F},
         }) {
        const TemporaryFolder folder("wav_writer_header");
        const std::string path = folder.path() + "/out.wav";
        rkau_desktop_wav_writer* writer = nullptr;
        REQUIRE(create(path, 44100, layout.channels, &writer) == RKAU_OK);
        const std::vector<float> frames(std::size_t{3} * layout.channels, 0.5F);
        CHECK(rkau_desktop_wav_writer_write(writer, frames.data(), 3) == RKAU_OK);
        CHECK(rkau_desktop_wav_writer_close(writer) == RKAU_OK);
        check_header(read_bytes(path), 44100, layout, 3);
    }
}

TEST_CASE("wav writer writes a valid file with no frames") {
    const TemporaryFolder folder("wav_writer_empty");
    const std::string path = folder.path() + "/out.wav";
    rkau_desktop_wav_writer* writer = nullptr;
    REQUIRE(create(path, sample_rate, 2, &writer) == RKAU_OK);
    CHECK(rkau_desktop_wav_writer_write(writer, nullptr, 0) == RKAU_OK);
    CHECK(rkau_desktop_wav_writer_close(writer) == RKAU_OK);
    const std::optional<WavAudio> audio = read_wav(path);
    REQUIRE(audio.has_value());
    CHECK(audio->samples.empty());
}

TEST_CASE("wav writer writes the offline render of a context that matches the silence golden") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    const TemporaryFolder folder("wav_writer_render");
    const std::string path = folder.path() + "/render.wav";
    rkau_desktop_wav_writer* writer = nullptr;
    REQUIRE(create(path, rakit::test::default_sample_rate, 2, &writer) == RKAU_OK);
    // 4800 frames in blocks of 512, as an audio callback gives them.
    constexpr std::uint32_t total = 4800;
    constexpr std::uint32_t block = 512;
    std::vector<float> frames(std::size_t{block} * 2);
    for (std::uint32_t done = 0; done < total; done += block) {
        const std::uint32_t count = std::min(block, total - done);
        CHECK(rkau_context_render(context.get(), frames.data(), count) == RKAU_OK);
        CHECK(rkau_desktop_wav_writer_write(writer, frames.data(), count) == RKAU_OK);
    }
    CHECK(rkau_desktop_wav_writer_close(writer) == RKAU_OK);
    const std::optional<WavAudio> audio = read_wav(path);
    REQUIRE(audio.has_value());
    CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "silence_stereo", *audio));
}

TEST_CASE("wav writer writes to a path with characters outside ASCII") {
    const TemporaryFolder folder("wav_writer_utf8");
    const std::string path = folder.path() + "/\xC3\xA9t\xC3\xA9 \xE9\x9F\xB3.wav";
    rkau_desktop_wav_writer* writer = nullptr;
    REQUIRE(create(path, sample_rate, 2, &writer) == RKAU_OK);
    const std::vector<float> frames{0.5F, -0.5F};
    CHECK(rkau_desktop_wav_writer_write(writer, frames.data(), 1) == RKAU_OK);
    CHECK(rkau_desktop_wav_writer_close(writer) == RKAU_OK);
    const std::optional<WavAudio> audio = read_wav(path);
    REQUIRE(audio.has_value());
    CHECK(audio->samples == frames);
}

TEST_CASE("wav writer create rejects bad arguments and clears the output") {
    const TemporaryFolder folder("wav_writer_arguments");
    const std::string path = folder.path() + "/out.wav";
    int marker = 0;
    auto* writer = reinterpret_cast<rkau_desktop_wav_writer*>(&marker);
    CHECK(rkau_desktop_wav_writer_create(path.data(), path.size(), sample_rate, 2, nullptr) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_desktop_wav_writer_create(nullptr, 4, sample_rate, 2, &writer) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(writer == nullptr);
    writer = reinterpret_cast<rkau_desktop_wav_writer*>(&marker);
    CHECK(rkau_desktop_wav_writer_create(path.data(), 0, sample_rate, 2, &writer) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(writer == nullptr);
    const std::string with_zero = path + std::string(1, '\0') + "x";
    CHECK(create(with_zero, sample_rate, 2, &writer) == RKAU_ERROR_INVALID_ARGUMENT);
    for (const std::uint32_t rate : {0U, RKAU_MIN_SAMPLE_RATE - 1, RKAU_MAX_SAMPLE_RATE + 1}) {
        CHECK(create(path, rate, 2, &writer) == RKAU_ERROR_INVALID_ARGUMENT);
    }
    for (const std::uint32_t channels : {0U, 1U, 3U, 7U, 9U}) {
        CHECK(create(path, sample_rate, channels, &writer) == RKAU_ERROR_INVALID_ARGUMENT);
    }
    CHECK(writer == nullptr);
    CHECK(!std::filesystem::exists(std::filesystem::path(folder.path()) / "out.wav"));
}

TEST_CASE("wav writer create gives a file write error for a folder that does not exist") {
    const TemporaryFolder folder("wav_writer_no_folder");
    const std::string path = folder.path() + "/missing/out.wav";
    rkau_desktop_wav_writer* writer = nullptr;
    CHECK(create(path, sample_rate, 2, &writer) == RKAU_ERROR_FILE_WRITE);
    CHECK(writer == nullptr);
}

TEST_CASE("wav writer write rejects a null writer and null frames") {
    const std::vector<float> frames{0.0F, 0.0F};
    CHECK(rkau_desktop_wav_writer_write(nullptr, frames.data(), 1) == RKAU_ERROR_INVALID_ARGUMENT);
    const TemporaryFolder folder("wav_writer_null_frames");
    rkau_desktop_wav_writer* writer = nullptr;
    REQUIRE(create(folder.path() + "/out.wav", sample_rate, 2, &writer) == RKAU_OK);
    CHECK(rkau_desktop_wav_writer_write(writer, nullptr, 1) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_desktop_wav_writer_close(writer) == RKAU_OK);
}

TEST_CASE("wav writer refuses frames that would make the file larger than 4 GiB") {
    const TemporaryFolder folder("wav_writer_limit");
    const std::string path = folder.path() + "/out.wav";
    rkau_desktop_wav_writer* writer = nullptr;
    REQUIRE(create(path, sample_rate, 8, &writer) == RKAU_OK);
    // The writer checks the size before it reads a frame, so one frame of
    // memory is enough.
    const std::vector<float> frame(8, 0.0F);
    CHECK(rkau_desktop_wav_writer_write(writer, frame.data(), 1) == RKAU_OK);
    CHECK(rkau_desktop_wav_writer_write(writer, frame.data(), 0xFFFFFFFFU) ==
          RKAU_ERROR_FILE_WRITE);
    CHECK(rkau_desktop_wav_writer_write(writer, frame.data(), 1) == RKAU_ERROR_FILE_WRITE);
    CHECK(rkau_desktop_wav_writer_write(writer, nullptr, 0) == RKAU_ERROR_FILE_WRITE);
    CHECK(rkau_desktop_wav_writer_close(writer) == RKAU_ERROR_FILE_WRITE);
    // A file that is not complete never gets the name.
    CHECK(!exists(path));
    CHECK(!exists(path + ".partial"));
}

TEST_CASE("wav writer keeps the earlier file at the path until a close succeeds") {
    const TemporaryFolder folder("wav_writer_replace");
    const std::string path = folder.path() + "/out.wav";
    const std::vector<float> first{0.5F, -0.5F};
    rkau_desktop_wav_writer* writer = nullptr;
    REQUIRE(create(path, sample_rate, 2, &writer) == RKAU_OK);
    CHECK(rkau_desktop_wav_writer_write(writer, first.data(), 1) == RKAU_OK);
    CHECK(rkau_desktop_wav_writer_close(writer) == RKAU_OK);
    const std::string first_bytes = read_bytes(path);

    // A second render to the same path: while it runs, the first file stays.
    const std::vector<float> second{0.25F, 0.125F, -0.25F, -0.125F};
    REQUIRE(create(path, sample_rate, 2, &writer) == RKAU_OK);
    CHECK(rkau_desktop_wav_writer_write(writer, second.data(), 2) == RKAU_OK);
    CHECK(read_bytes(path) == first_bytes);
    CHECK(rkau_desktop_wav_writer_close(writer) == RKAU_OK);
    const std::optional<WavAudio> audio = read_wav(path);
    REQUIRE(audio.has_value());
    CHECK(audio->samples == second);
    CHECK(!exists(path + ".partial"));
}

TEST_CASE("wav writer keeps the earlier file at the path when a render fails") {
    const TemporaryFolder folder("wav_writer_failed_replace");
    const std::string path = folder.path() + "/out.wav";
    const std::vector<float> frames{0.5F, -0.5F};
    rkau_desktop_wav_writer* writer = nullptr;
    REQUIRE(create(path, sample_rate, 2, &writer) == RKAU_OK);
    CHECK(rkau_desktop_wav_writer_write(writer, frames.data(), 1) == RKAU_OK);
    CHECK(rkau_desktop_wav_writer_close(writer) == RKAU_OK);
    const std::string first_bytes = read_bytes(path);

    REQUIRE(create(path, sample_rate, 2, &writer) == RKAU_OK);
    CHECK(rkau_desktop_wav_writer_write(writer, frames.data(), 0xFFFFFFFFU) ==
          RKAU_ERROR_FILE_WRITE);
    CHECK(rkau_desktop_wav_writer_close(writer) == RKAU_ERROR_FILE_WRITE);
    CHECK(read_bytes(path) == first_bytes);
    CHECK(!exists(path + ".partial"));
}

TEST_CASE("wav writer close gives a file write error when the path is a folder") {
    const TemporaryFolder folder("wav_writer_path_folder");
    const std::string path = folder.path() + "/taken";
    std::filesystem::create_directory(std::filesystem::path(path));
    rkau_desktop_wav_writer* writer = nullptr;
    REQUIRE(create(path, sample_rate, 2, &writer) == RKAU_OK);
    CHECK(rkau_desktop_wav_writer_close(writer) == RKAU_ERROR_FILE_WRITE);
    CHECK(std::filesystem::is_directory(std::filesystem::path(path)));
    CHECK(!exists(path + ".partial"));
}

TEST_CASE("wav writer close accepts a null writer") {
    CHECK(rkau_desktop_wav_writer_close(nullptr) == RKAU_OK);
}

#ifdef __linux__
namespace {

// Limits the size of files that this process writes, for one scope. A write
// past the limit then fails with EFBIG, as on a full disk, and the signal
// that the system sends for it is ignored.
class FileSizeLimit {
  public:
    explicit FileSizeLimit(rlim_t bytes) noexcept : old_signal_(std::signal(SIGXFSZ, SIG_IGN)) {
        getrlimit(RLIMIT_FSIZE, &old_limit_);
        rlimit limit = old_limit_;
        limit.rlim_cur = bytes;
        setrlimit(RLIMIT_FSIZE, &limit);
    }
    ~FileSizeLimit() {
        setrlimit(RLIMIT_FSIZE, &old_limit_);
        std::signal(SIGXFSZ, old_signal_);
    }
    FileSizeLimit(const FileSizeLimit&) = delete;
    FileSizeLimit& operator=(const FileSizeLimit&) = delete;
    FileSizeLimit(FileSizeLimit&&) = delete;
    FileSizeLimit& operator=(FileSizeLimit&&) = delete;

  private:
    rlimit old_limit_{};
    void (*old_signal_)(int);
};

} // namespace

TEST_CASE("wav writer create gives a file write error when the header cannot be written") {
    const TemporaryFolder folder("wav_writer_header_fails");
    const std::string path = folder.path() + "/out.wav";
    rkau_desktop_wav_writer* writer = nullptr;
    {
        const FileSizeLimit limit(40);
        CHECK(create(path, sample_rate, 2, &writer) == RKAU_ERROR_FILE_WRITE);
    }
    CHECK(writer == nullptr);
    CHECK(!exists(path));
    CHECK(!exists(path + ".partial"));
}

TEST_CASE("wav writer reports a failed write, writes no more and leaves no file") {
    const TemporaryFolder folder("wav_writer_write_fails");
    const std::string path = folder.path() + "/out.wav";
    rkau_desktop_wav_writer* writer = nullptr;
    {
        const FileSizeLimit limit(100000);
        REQUIRE(create(path, sample_rate, 2, &writer) == RKAU_OK);
        // More than the limit, and more than the buffer of the C library, so
        // that the error shows at once.
        const std::vector<float> frames(std::size_t{2} * 65536, 0.25F);
        CHECK(rkau_desktop_wav_writer_write(writer, frames.data(), 65536) == RKAU_ERROR_FILE_WRITE);
        CHECK(rkau_desktop_wav_writer_write(writer, frames.data(), 1) == RKAU_ERROR_FILE_WRITE);
        CHECK(rkau_desktop_wav_writer_close(writer) == RKAU_ERROR_FILE_WRITE);
    }
    CHECK(!exists(path));
    CHECK(!exists(path + ".partial"));
}
#endif
