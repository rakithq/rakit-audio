// Tests of streams through the C API: the host stream interface, late
// reads and the stream pool.
#include "golden_audio.hpp"
#include "golden_wav.hpp"
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_test.hpp"
#include "test_host.hpp"
#include "wav_bytes.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::max_difference;
using rakit::test::MemoryStreams;
using rakit::test::peak;
using rakit::test::TestHost;

namespace {

constexpr float tolerance = 1e-5F;

std::uint64_t underruns(const rkau_context* context) {
    rkau_debug_counters counters{};
    counters.struct_size = sizeof(counters);
    CHECK(rkau_debug_get_counters(context, &counters) == RKAU_OK);
    return counters.stream_underruns;
}

std::vector<float> render(rkau_context* context, std::uint32_t frames) {
    std::vector<float> samples(std::size_t{frames} * 2, 99.0F);
    rkau_context_render(context, samples.data(), frames);
    return samples;
}

// A host with the events "stream" and "memory" of one sound file: one with
// the load mode stream, one compressed, to compare the two.
class StreamHost {
  public:
    StreamHost(std::string_view file_name, const std::string& bytes, std::string_view settings) {
        const std::string name(file_name);
        host.files.add("events.toml", "[events.stream]\nsounds = ['" + name +
                                          "']\nload = 'stream'\n" + std::string(settings) +
                                          "\n[events.memory]\nsounds = ['" + name + "']\n" +
                                          std::string(settings) + "\n");
        host.files.add(name, bytes);
        host.streams.add(name, bytes);
        desc = host.context_desc();
    }
    StreamHost(const StreamHost&) = delete;
    StreamHost& operator=(const StreamHost&) = delete;
    StreamHost(StreamHost&&) = delete;
    StreamHost& operator=(StreamHost&&) = delete;
    ~StreamHost() {
        // A pending read keeps the context: complete it, then destroy.
        host.streams.set_mode(MemoryStreams::Mode::synchronous);
        host.streams.hold(false);
        host.streams.complete_reads();
        rkau_context_destroy(context);
    }

    // Makes the context and loads the events. Gives false on a failure.
    bool start() {
        return rkau_context_create(&desc, &context) == RKAU_OK &&
               rkau_event_file_load(context, "events.toml", 11) == RKAU_OK;
    }

    rkau_instance play(std::string_view event) {
        rkau_event_id event_id = 0;
        rkau_event_find(context, event.data(), event.size(), &event_id);
        rkau_instance instance = 0;
        last_play = rkau_event_play(context, event_id, &instance);
        return instance;
    }

    void update() const { rkau_context_update(context, 0.0F); }

    TestHost host;
    rkau_context_desc desc{};
    rkau_context* context = nullptr;
    rkau_result last_play = RKAU_OK;
};

// Plays `event` of `stream_host` and renders `frames` frames, with an update
// before each block of 1024 frames.
std::vector<float> play_and_render(StreamHost& stream_host, std::string_view event,
                                   std::uint32_t frames) {
    stream_host.play(event);
    std::vector<float> all;
    for (std::uint32_t done = 0; done < frames; done += 1024) {
        stream_host.update();
        const std::vector<float> block =
            render(stream_host.context, std::min<std::uint32_t>(1024, frames - done));
        all.insert(all.end(), block.begin(), block.end());
    }
    return all;
}

} // namespace

TEST_CASE("a stream with small blocks plays the same samples as the compressed sound") {
    for (const std::uint32_t blocks : {RKAU_MIN_STREAM_BLOCKS_AHEAD, 4U}) {
        StreamHost streamed("sweep.ogg", rakit::test::golden_bytes("input_vorbis_sweep_mono.ogg"),
                            "");
        streamed.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
        streamed.desc.stream_blocks_ahead = blocks;
        REQUIRE(streamed.start());
        StreamHost memory("sweep.ogg", rakit::test::golden_bytes("input_vorbis_sweep_mono.ogg"),
                          "");
        REQUIRE(memory.start());
        // 2 seconds at 22,050 Hz play as 96,000 frames at 48,000 Hz.
        const std::vector<float> stream = play_and_render(streamed, "stream", 100000);
        const std::vector<float> compressed = play_and_render(memory, "memory", 100000);
        CHECK(peak(compressed) > 0.3F);
        CHECK(max_difference(stream, compressed) <= tolerance);
        CHECK(underruns(streamed.context) == 0);
        CHECK(streamed.host.streams.total_reads() > 4);
        CHECK(streamed.host.streams.errors() == 0);
    }
}

TEST_CASE("a looped stream with small blocks plays the same samples as the compressed sound") {
    StreamHost streamed("sweep.ogg", rakit::test::golden_bytes("input_vorbis_sweep_mono.ogg"),
                        "loop = true");
    streamed.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    streamed.desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    REQUIRE(streamed.start());
    StreamHost memory("sweep.ogg", rakit::test::golden_bytes("input_vorbis_sweep_mono.ogg"),
                      "loop = true");
    REQUIRE(memory.start());
    const std::vector<float> stream = play_and_render(streamed, "stream", 250000);
    const std::vector<float> compressed = play_and_render(memory, "memory", 250000);
    CHECK(max_difference(stream, compressed) <= tolerance);
    CHECK(underruns(streamed.context) == 0);
}

TEST_CASE("a wav stream plays the same samples as the decoded sound, also across blocks") {
    // 24-bit stereo frames have 6 bytes, so frames cross the 4096-byte
    // blocks, and the WAV file has a chunk after its samples.
    std::vector<double> values;
    values.reserve(20000);
    for (int index = 0; index < 20000; ++index) {
        values.push_back(0.5 * std::sin(index * 0.01) * (index % 2 == 0 ? 1.0 : -0.5));
    }
    std::string wav = rakit::test::make_wav(
        rakit::test::WavSpec{.encoding = rakit::test::WavEncoding::pcm24, .channel_count = 2},
        values);
    wav += std::string("junk\x04\x00\x00\x00"
                       "abcd",
                       12);
    for (const bool loop : {false, true}) {
        const std::string settings = loop ? "loop = true" : "";
        StreamHost streamed("a.wav", wav, settings);
        // Three blocks hold the 6144 bytes of 1024 frames between two
        // updates, and the last block crosses to the first in the mirror.
        streamed.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
        streamed.desc.stream_blocks_ahead = 3;
        REQUIRE(streamed.start());
        StreamHost memory("a.wav", wav, settings);
        REQUIRE(memory.start());
        const std::vector<float> stream = play_and_render(streamed, "stream", 25000);
        const std::vector<float> decoded = play_and_render(memory, "memory", 25000);
        CHECK(peak(decoded) > 0.4F);
        CHECK(max_difference(stream, decoded) <= tolerance);
        CHECK(underruns(streamed.context) == 0);
    }
}

// Each pass through a looped file ends with a short block. The smallest
// ring must still have the first block of the next pass read in time, also
// for PCM at a high data rate (24-bit stereo at 48 kHz: 682 frames in 4 KiB).
TEST_CASE("a looped wav stream with the smallest ring loops with no gap and no underrun") {
    std::vector<double> values;
    values.reserve(std::size_t{2} * 12345);
    for (int index = 0; index < 2 * 12345; ++index) {
        values.push_back(0.4 * std::sin(index * 0.003));
    }
    const std::string wav = rakit::test::make_wav(
        rakit::test::WavSpec{.encoding = rakit::test::WavEncoding::pcm24, .channel_count = 2},
        values);
    StreamHost streamed("a.wav", wav, "loop = true");
    streamed.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    streamed.desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    REQUIRE(streamed.start());
    StreamHost memory("a.wav", wav, "loop = true");
    REQUIRE(memory.start());
    // 480 frames for each update: 100 game frames per second.
    streamed.play("stream");
    memory.play("memory");
    for (int step = 0; step < 300; ++step) {
        streamed.update();
        memory.update();
        const std::vector<float> stream = render(streamed.context, 480);
        const std::vector<float> decoded = render(memory.context, 480);
        // The host reads at once, so both start at the first update.
        if (max_difference(stream, decoded) > tolerance) {
            CHECK(max_difference(stream, decoded) <= tolerance);
            break;
        }
    }
    CHECK(underruns(streamed.context) == 0);
}

TEST_CASE("a stream starts only when its first blocks are read") {
    StreamHost streamed("loop.ogg", rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg"), "");
    streamed.host.streams.set_mode(MemoryStreams::Mode::deferred);
    REQUIRE(streamed.start());
    REQUIRE(streamed.play("stream") != 0);
    streamed.update();
    CHECK(streamed.host.streams.open_streams() == 1);
    CHECK(streamed.host.streams.pending_reads() == 1);
    CHECK(peak(render(streamed.context, 1024)) == 0.0F);
    streamed.update();
    CHECK(peak(render(streamed.context, 1024)) == 0.0F);
    CHECK(underruns(streamed.context) == 0);
    CHECK(streamed.host.streams.complete_reads() == 1);
    streamed.update();
    const std::vector<float> played = render(streamed.context, 12000);
    const rakit::test::WavAudio decoded =
        rakit::test::golden_audio("vorbis_loop_stereo_decoded.wav");
    CHECK(max_difference(played, decoded.samples) <= tolerance);
}

TEST_CASE("a late stream block plays silence, counts an underrun, and the stream goes on") {
    StreamHost streamed("sweep.ogg", rakit::test::golden_bytes("input_vorbis_sweep_mono.ogg"), "");
    streamed.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    streamed.desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    streamed.host.streams.set_mode(MemoryStreams::Mode::deferred);
    REQUIRE(streamed.start());
    StreamHost memory("sweep.ogg", rakit::test::golden_bytes("input_vorbis_sweep_mono.ogg"), "");
    REQUIRE(memory.start());
    const std::vector<float> compressed = play_and_render(memory, "memory", 100000);

    streamed.play("stream");
    std::vector<float> played;
    std::size_t silent_blocks = 0;
    for (int step = 0; step < 400; ++step) {
        streamed.update();
        // The disk completes each read, except the reads of steps 20 to 149:
        // the stream runs out of blocks.
        if (step < 20 || step >= 150) {
            streamed.host.streams.complete_reads();
        }
        const std::vector<float> block = render(streamed.context, 1024);
        // The stream starts one update later than the compressed sound, when
        // its first block is read.
        if (peak(block) == 0.0F) {
            if (!played.empty()) {
                ++silent_blocks;
            }
            continue;
        }
        played.insert(played.end(), block.begin(), block.end());
    }
    CHECK(underruns(streamed.context) == 1);
    CHECK(silent_blocks > 0);
    // Apart from the silence, the stream plays all samples: a late block
    // delays the sound, it does not drop it. The 2 seconds of the file play
    // as 96,000 frames. The block that ran out ends with silence, so only
    // the samples before it are equal.
    REQUIRE(played.size() >= std::size_t{96000} * 2);
    const std::size_t equal = std::size_t{1024} * 2 * 20;
    CHECK(max_difference(std::vector<float>(played.begin(), played.begin() + equal),
                         std::vector<float>(compressed.begin(), compressed.begin() + equal)) <=
          tolerance);
}

TEST_CASE("a 3D stream that waits for a late block moves its channel shares in the silence") {
    StreamHost streamed(
        "level.wav",
        rakit::test::make_wav(rakit::test::WavSpec{.encoding = rakit::test::WavEncoding::float32},
                              std::vector<double>(48000, 0.5)),
        "loop = true\nspatial = {}");
    streamed.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    streamed.desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    streamed.host.streams.set_mode(MemoryStreams::Mode::deferred);
    REQUIRE(streamed.start());
    const rkau_instance instance = streamed.play("stream");
    rkau_instance_position place{};
    place.struct_size = sizeof(place);
    place.position = rkau_vector3{.x = 1.0F, .y = 0.0F, .z = 0.0F};
    REQUIRE(rkau_instance_set_position(streamed.context, instance, &place) == RKAU_OK);
    for (int step = 0; step < 4; ++step) {
        streamed.update();
        streamed.host.streams.complete_reads();
        render(streamed.context, 1024);
    }
    // No more reads complete: the stream runs out of blocks and is silent.
    for (int step = 0; step < 6; ++step) {
        streamed.update();
        render(streamed.context, 1024);
    }
    REQUIRE(underruns(streamed.context) == 1);
    // The sound goes to the left while the stream waits: the 5 ms ramp of
    // the shares passes in the silence.
    place.position.x = -1.0F;
    REQUIRE(rkau_instance_set_position(streamed.context, instance, &place) == RKAU_OK);
    streamed.update();
    CHECK(peak(render(streamed.context, 1024)) == 0.0F);
    streamed.host.streams.complete_reads();
    streamed.update();
    streamed.host.streams.complete_reads();
    const std::vector<float> resumed = render(streamed.context, 1024);
    float left = 0.0F;
    float right = 0.0F;
    for (std::size_t frame = 0; frame < 1024; ++frame) {
        left = std::fmax(left, std::fabs(resumed[frame * 2]));
        right = std::fmax(right, std::fabs(resumed[(frame * 2) + 1]));
    }
    CHECK(left > 0.4F);
    CHECK(right == 0.0F);
}

namespace {

// A 3D stream event of a constant level 0.5 on the right (1,0,0), with the
// smallest ring and reads that complete only in complete_reads(). After 4
// updates with complete reads, no read completes: the stream plays the
// blocks in its ring, then waits.
class WaitingStream {
  public:
    WaitingStream()
        : streamed("level.wav",
                   rakit::test::make_wav(
                       rakit::test::WavSpec{.encoding = rakit::test::WavEncoding::float32},
                       std::vector<double>(48000, 0.5)),
                   "loop = true\nspatial = {}") {
        streamed.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
        streamed.desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
        streamed.host.streams.set_mode(MemoryStreams::Mode::deferred);
        if (!streamed.start()) {
            return;
        }
        instance = streamed.play("stream");
        place(1.0F);
        for (int step = 0; step < 4; ++step) {
            streamed.update();
            streamed.host.streams.complete_reads();
            render(streamed.context, 1024);
        }
    }

    void place(float x_value) const {
        rkau_instance_position position{};
        position.struct_size = sizeof(position);
        position.position = rkau_vector3{.x = x_value, .y = 0.0F, .z = 0.0F};
        rkau_instance_set_position(streamed.context, instance, &position);
    }

    StreamHost streamed;
    rkau_instance instance = 0;
};

} // namespace

TEST_CASE(
    "a 3D stream that waits in the middle of a block ramps its shares in the frames it plays") {
    // The frames that the ring still holds after the start.
    std::size_t held = 0;
    {
        const WaitingStream first;
        const std::vector<float> samples = render(first.streamed.context, 8192);
        while (held < 8192 && samples[(held * 2) + 1] != 0.0F) {
            ++held;
        }
    }
    REQUIRE(held > 200);
    REQUIRE(held < 8192);
    const WaitingStream second;
    render(second.streamed.context, static_cast<std::uint32_t>(held - 100));
    // The sound goes to the left 100 frames before the stream waits.
    second.place(-1.0F);
    second.streamed.update();
    const std::vector<float> samples = render(second.streamed.context, 512);
    // Frame N has N + 1 steps of the ramp of 240 frames, then silence.
    for (const std::size_t frame : {0U, 49U, 99U}) {
        const double part = static_cast<double>(frame + 1) / 240.0;
        CHECK(std::fabs(static_cast<double>(samples[frame * 2]) - (0.5 * part)) < 1e-5);
        CHECK(std::fabs(static_cast<double>(samples[(frame * 2) + 1]) - (0.5 * (1.0 - part))) <
              1e-5);
    }
    CHECK(samples[200] == 0.0F);
}

TEST_CASE("context destroy refuses while a stream read is pending, and closes the streams") {
    TestHost host;
    host.files.add("events.toml", "[events.s]\nsounds = ['loop.ogg']\nload = 'stream'\n");
    host.streams.add("loop.ogg", rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg"));
    host.streams.set_mode(MemoryStreams::Mode::deferred);
    const rkau_context_desc desc = host.context_desc();
    rkau_context* context = nullptr;
    REQUIRE(rkau_context_create(&desc, &context) == RKAU_OK);
    REQUIRE(rkau_event_file_load(context, "events.toml", 11) == RKAU_OK);
    rkau_event_id event_id = 0;
    REQUIRE(rkau_event_find(context, "s", 1, &event_id) == RKAU_OK);
    REQUIRE(rkau_event_play(context, event_id, nullptr) == RKAU_OK);
    REQUIRE(rkau_context_update(context, 0.0F) == RKAU_OK);
    REQUIRE(host.streams.pending_reads() == 1);
    CHECK(rkau_context_destroy(context) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(host.streams.complete_reads() == 1);
    CHECK(rkau_context_destroy(context) == RKAU_OK);
    CHECK(host.streams.open_streams() == 0);
    CHECK(host.streams.errors() == 0);
    CHECK(host.allocator.live_allocations() == 0);
}

TEST_CASE("stream read complete rejects a null request and a second completion") {
    CHECK(rkau_stream_read_complete(nullptr, RKAU_OK, 0) == RKAU_ERROR_INVALID_ARGUMENT);
    // The host of this test completes each read twice: the second one must
    // fail and change nothing.
    struct Twice {
        static rkau_result open(void* /*user_data*/, const char* /*path*/,
                                std::size_t /*path_length*/, void** out_stream,
                                std::uint64_t* out_size) noexcept {
            *out_stream = reinterpret_cast<void*>(std::uintptr_t{1});
            *out_size = 8;
            return RKAU_OK;
        }
        static rkau_result read(void* user_data, void* /*stream*/, std::uint64_t /*offset*/,
                                void* buffer, std::size_t size,
                                rkau_stream_request* request) noexcept {
            std::fill_n(static_cast<char*>(buffer), size, 'x');
            auto* results = static_cast<std::vector<rkau_result>*>(user_data);
            results->push_back(rkau_stream_read_complete(request, RKAU_OK, size));
            results->push_back(rkau_stream_read_complete(request, RKAU_OK, size));
            return RKAU_OK;
        }
        static void close(void* /*user_data*/, void* /*stream*/) noexcept {}
    };
    std::vector<rkau_result> results;
    TestHost host;
    host.files.add("events.toml", "[events.s]\nsounds = ['x.ogg']\nload = 'stream'\n");
    rkau_context_desc desc = host.context_desc();
    desc.streams = rkau_stream_interface{
        .user_data = &results,
        .open = &Twice::open,
        .read = &Twice::read,
        .close = &Twice::close,
    };
    rkau_context* context = nullptr;
    REQUIRE(rkau_context_create(&desc, &context) == RKAU_OK);
    REQUIRE(rkau_event_file_load(context, "events.toml", 11) == RKAU_OK);
    rkau_event_id event_id = 0;
    REQUIRE(rkau_event_find(context, "s", 1, &event_id) == RKAU_OK);
    REQUIRE(rkau_event_play(context, event_id, nullptr) == RKAU_OK);
    REQUIRE(rkau_context_update(context, 0.0F) == RKAU_OK);
    REQUIRE(results.size() == 2);
    CHECK(results[0] == RKAU_OK);
    CHECK(results[1] == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_context_destroy(context) == RKAU_OK);
}

TEST_CASE("a failed stream read stops the sound of the stream") {
    StreamHost streamed("sweep.ogg", rakit::test::golden_bytes("input_vorbis_sweep_mono.ogg"), "");
    streamed.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    streamed.desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    REQUIRE(streamed.start());
    const rkau_instance instance = streamed.play("stream");
    streamed.update();
    CHECK(peak(render(streamed.context, 4096)) > 0.0F);
    streamed.host.streams.fail_reads(true);
    for (int step = 0; step < 50; ++step) {
        streamed.update();
        render(streamed.context, 4096);
    }
    CHECK(rkau_instance_stop(streamed.context, instance, 0.0F) == RKAU_ERROR_STALE_HANDLE);
    CHECK(streamed.host.streams.open_streams() == 0);
    CHECK(streamed.host.streams.errors() == 0);
}

// A looped stream, so that only the short read can end its sound.
TEST_CASE("a stream read with fewer bytes than asked stops the sound of the stream") {
    StreamHost streamed("sweep.ogg", rakit::test::golden_bytes("input_vorbis_sweep_mono.ogg"),
                        "loop = true");
    streamed.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    streamed.desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    REQUIRE(streamed.start());
    const rkau_instance instance = streamed.play("stream");
    streamed.update();
    CHECK(peak(render(streamed.context, 4096)) > 0.0F);
    streamed.host.streams.short_reads(true);
    for (int step = 0; step < 50; ++step) {
        streamed.update();
        render(streamed.context, 4096);
    }
    CHECK(rkau_instance_stop(streamed.context, instance, 0.0F) == RKAU_ERROR_STALE_HANDLE);
    CHECK(streamed.host.streams.open_streams() == 0);
}

TEST_CASE("a failed first stream read ends the instance, and the stream closes") {
    StreamHost streamed("loop.ogg", rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg"), "");
    streamed.host.streams.fail_reads(true);
    REQUIRE(streamed.start());
    const rkau_instance instance = streamed.play("stream");
    streamed.update();
    streamed.update();
    CHECK(rkau_instance_stop(streamed.context, instance, 0.0F) == RKAU_ERROR_STALE_HANDLE);
    CHECK(streamed.host.streams.open_streams() == 0);
}

TEST_CASE("a stream read that the host refuses is asked again at a later update") {
    StreamHost streamed("loop.ogg", rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg"), "");
    streamed.host.streams.refuse_reads(true);
    REQUIRE(streamed.start());
    streamed.play("stream");
    streamed.update();
    streamed.update();
    CHECK(streamed.host.streams.total_reads() == 0);
    CHECK(peak(render(streamed.context, 1024)) == 0.0F);
    streamed.host.streams.refuse_reads(false);
    streamed.update();
    CHECK(streamed.host.streams.total_reads() == 1);
    CHECK(peak(render(streamed.context, 4800)) > 0.1F);
}

TEST_CASE("a stream play gives POOL_FULL when no stream is free, until the stream ends") {
    StreamHost streamed("loop.ogg", rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg"), "");
    streamed.desc.max_streams = 1;
    REQUIRE(streamed.start());
    CHECK(streamed.play("stream") != 0);
    CHECK(streamed.play("stream") == 0);
    CHECK(streamed.last_play == RKAU_ERROR_POOL_FULL);
    // The compressed event needs a decoder only.
    CHECK(streamed.play("memory") != 0);
    streamed.update();
    render(streamed.context, 13000);
    streamed.update();
    CHECK(streamed.host.streams.open_streams() == 0);
    CHECK(streamed.play("stream") != 0);
}

TEST_CASE("a stream stopped while its reads are pending closes when they are done") {
    StreamHost streamed("sweep.ogg", rakit::test::golden_bytes("input_vorbis_sweep_mono.ogg"), "");
    streamed.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    streamed.host.streams.set_mode(MemoryStreams::Mode::deferred);
    REQUIRE(streamed.start());
    const rkau_instance instance = streamed.play("stream");
    streamed.update();
    REQUIRE(streamed.host.streams.pending_reads() > 0);
    CHECK(rkau_instance_stop(streamed.context, instance, 0.0F) == RKAU_OK);
    streamed.update();
    streamed.update();
    CHECK(streamed.host.streams.open_streams() == 1);
    streamed.host.streams.complete_reads();
    streamed.update();
    CHECK(streamed.host.streams.open_streams() == 0);
    CHECK(streamed.host.streams.errors() == 0);
}

TEST_CASE("a stream of a file that is not a sound plays nothing and closes") {
    StreamHost streamed("a.ogg", "this is not a sound file", "");
    REQUIRE(streamed.start());
    const rkau_instance instance = streamed.play("stream");
    streamed.update();
    streamed.update();
    CHECK(rkau_instance_stop(streamed.context, instance, 0.0F) == RKAU_ERROR_STALE_HANDLE);
    CHECK(streamed.host.streams.open_streams() == 0);
}

TEST_CASE("a vorbis stream that needs more decoder memory plays nothing and closes") {
    StreamHost streamed("loop.ogg", rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg"), "");
    streamed.desc.decoder_memory_size = 64 * 1024;
    REQUIRE(streamed.start());
    // The load cannot read a stream, so only the compressed event gets a
    // warning.
    CHECK(streamed.host.diagnostics.text() ==
          "warning events.toml:6:11 cannot use the sound file 'loop.ogg': the sound needs more "
          "decoder memory than decoder_memory_size gives\n");
    const rkau_instance instance = streamed.play("stream");
    streamed.update();
    CHECK(peak(render(streamed.context, 1024)) == 0.0F);
    streamed.update();
    CHECK(rkau_instance_stop(streamed.context, instance, 0.0F) == RKAU_ERROR_STALE_HANDLE);
    CHECK(streamed.host.streams.open_streams() == 0);
}

namespace {

// A stream host whose callbacks call rkau_context_destroy and
// rkau_context_update on the context that calls them, and keep the results.
struct ReentrantStreams {
    rkau_context* context = nullptr;
    std::string file;
    std::vector<rkau_result> destroy_in_open;
    std::vector<rkau_result> destroy_in_close;
    std::vector<rkau_result> update_in_read;
    // The event that the callbacks play, or 0, and the instance that they
    // stop, and the results.
    rkau_event_id play_event = 0;
    rkau_instance stop_instance = 0;
    std::vector<rkau_result> plays;
    std::vector<rkau_result> stops;
    std::vector<rkau_result> loads_in_close;
    // The parameter that the callbacks set on play_event and on
    // stop_instance, or 0, and the results.
    rkau_param_id set_param = 0;
    std::vector<rkau_result> sets;
    // The callbacks set the listener and the place of stop_instance, and the
    // results.
    bool set_places = false;
    std::vector<rkau_result> places;

    void play_and_stop() {
        if (set_places) {
            rkau_listener listener{};
            listener.struct_size = sizeof(listener);
            rkau_instance_position position{};
            position.struct_size = sizeof(position);
            places.push_back(rkau_listener_set(context, &listener));
            places.push_back(rkau_instance_set_position(context, stop_instance, &position));
            return;
        }
        if (set_param != 0) {
            sets.push_back(rkau_event_set_param(context, play_event, set_param, 1.0F));
            sets.push_back(rkau_instance_set_param(context, stop_instance, set_param, 1.0F));
            return;
        }
        if (play_event != 0) {
            plays.push_back(rkau_event_play(context, play_event, nullptr));
        }
        if (stop_instance != 0) {
            stops.push_back(rkau_instance_stop(context, stop_instance, 0.0F));
        }
    }

    static rkau_result open(void* user_data, const char* /*path*/, std::size_t /*path_length*/,
                            void** out_stream, std::uint64_t* out_size) noexcept {
        auto* self = static_cast<ReentrantStreams*>(user_data);
        self->destroy_in_open.push_back(rkau_context_destroy(self->context));
        self->play_and_stop();
        *out_stream = self;
        *out_size = self->file.size();
        return RKAU_OK;
    }
    static rkau_result read(void* user_data, void* /*stream*/, std::uint64_t offset, void* buffer,
                            std::size_t size, rkau_stream_request* request) noexcept {
        auto* self = static_cast<ReentrantStreams*>(user_data);
        self->update_in_read.push_back(rkau_context_update(self->context, 0.0F));
        self->play_and_stop();
        std::copy_n(self->file.data() + offset, size, static_cast<char*>(buffer));
        rkau_stream_read_complete(request, RKAU_OK, size);
        return RKAU_OK;
    }
    static void close(void* user_data, void* /*stream*/) noexcept {
        auto* self = static_cast<ReentrantStreams*>(user_data);
        self->destroy_in_close.push_back(rkau_context_destroy(self->context));
        self->loads_in_close.push_back(rkau_event_file_load(self->context, "more.toml", 9));
        self->play_and_stop();
    }
};

// Makes the context of `streams` with its stream interface, loads an event
// file with a stream event, and gives the id of the event, or 0.
rkau_event_id start_reentrant(TestHost& host, ReentrantStreams& streams) {
    streams.file = rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg");
    host.files.add("events.toml", "[events.s]\nsounds = ['loop.ogg']\nload = 'stream'\n"
                                  "params.p = { range = [0, 1] }\n");
    host.files.add("more.toml", "");
    rkau_context_desc desc = host.context_desc();
    desc.streams = rkau_stream_interface{
        .user_data = &streams,
        .open = &ReentrantStreams::open,
        .read = &ReentrantStreams::read,
        .close = &ReentrantStreams::close,
    };
    rkau_event_id event_id = 0;
    if (rkau_context_create(&desc, &streams.context) != RKAU_OK ||
        rkau_event_file_load(streams.context, "events.toml", 11) != RKAU_OK ||
        rkau_event_find(streams.context, "s", 1, &event_id) != RKAU_OK) {
        return 0;
    }
    return event_id;
}

bool all_refused(const std::vector<rkau_result>& results) {
    return std::ranges::all_of(
        results, [](rkau_result result) { return result == RKAU_ERROR_INVALID_ARGUMENT; });
}

} // namespace

// The stream callbacks run inside rkau_event_file_load,
// rkau_context_update and rkau_context_destroy, which still use the
// context.
TEST_CASE("a stream callback cannot destroy the context or update it again") {
    TestHost host;
    ReentrantStreams streams;
    const rkau_event_id event_id = start_reentrant(host, streams);
    REQUIRE(event_id != 0);
    REQUIRE(rkau_event_play(streams.context, event_id, nullptr) == RKAU_OK);
    // The load opens and closes the stream once, the update opens it again
    // and reads it, and the play ends after its sound.
    REQUIRE(rkau_context_update(streams.context, 0.0F) == RKAU_OK);
    render(streams.context, 13000);
    REQUIRE(rkau_context_update(streams.context, 0.0F) == RKAU_OK);
    CHECK(streams.destroy_in_open.size() == 2);
    CHECK(streams.destroy_in_close.size() == 2);
    CHECK(!streams.update_in_read.empty());
    CHECK(all_refused(streams.destroy_in_open));
    CHECK(all_refused(streams.destroy_in_close));
    CHECK(all_refused(streams.update_in_read));
    CHECK(rkau_context_destroy(streams.context) == RKAU_OK);
}

TEST_CASE("a stream callback cannot destroy the context inside its destroy") {
    TestHost host;
    ReentrantStreams streams;
    const rkau_event_id event_id = start_reentrant(host, streams);
    REQUIRE(event_id != 0);
    // A stream that is open at the destroy closes inside it.
    REQUIRE(rkau_event_play(streams.context, event_id, nullptr) == RKAU_OK);
    REQUIRE(rkau_context_update(streams.context, 0.0F) == RKAU_OK);
    CHECK(rkau_context_destroy(streams.context) == RKAU_OK);
    REQUIRE(streams.destroy_in_close.size() == 2);
    CHECK(all_refused(streams.destroy_in_close));
    CHECK(all_refused(streams.loads_in_close));
    CHECK(host.allocator.live_allocations() == 0);
}

TEST_CASE("a stop with a fade ends a stream that waits for a late block after the fade time") {
    StreamHost streamed("sweep.ogg", rakit::test::golden_bytes("input_vorbis_sweep_mono.ogg"), "");
    streamed.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    streamed.desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    streamed.host.streams.set_mode(MemoryStreams::Mode::deferred);
    REQUIRE(streamed.start());
    const rkau_instance instance = streamed.play("stream");
    streamed.update();
    // The first blocks, then the end of the file for its length, up to the
    // update that starts the voice.
    double seconds = 0.0;
    rkau_length_kind kind = RKAU_LENGTH_UNKNOWN;
    for (int reads = 0; reads < 8 && kind == RKAU_LENGTH_UNKNOWN; ++reads) {
        streamed.host.streams.complete_reads();
        streamed.update();
        REQUIRE(rkau_instance_get_length(streamed.context, instance, &seconds, &kind) == RKAU_OK);
    }
    CHECK(kind == RKAU_LENGTH_EXACT);
    // The disk stops: the stream runs out of blocks.
    for (int step = 0; step < 100 && underruns(streamed.context) == 0; ++step) {
        streamed.update();
        render(streamed.context, 1024);
    }
    REQUIRE(underruns(streamed.context) == 1);
    CHECK(rkau_instance_stop(streamed.context, instance, 0.1F) == RKAU_OK);
    streamed.update();
    // 0.1 seconds are 4800 frames: the fade ends in silence.
    CHECK(peak(render(streamed.context, 4800)) == 0.0F);
    streamed.update();
    CHECK(rkau_instance_stop(streamed.context, instance, 0.0F) == RKAU_ERROR_STALE_HANDLE);
    // The decoder and the stream wait only for the reads of the host.
    CHECK(streamed.host.streams.open_streams() == 1);
    streamed.host.streams.complete_reads();
    streamed.update();
    CHECK(streamed.host.streams.open_streams() == 0);
}

namespace {

// The headers of the loop fixture, then an Ogg page whose packet goes on
// past the end of the page, with 10200 bytes: a packet larger than two
// blocks of 4096 bytes.
std::string file_with_a_large_packet() {
    const std::string file =
        rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg").substr(0, 4376);
    std::string page("OggS", 4);
    page += std::string(1, '\0');               // version
    page += std::string(1, '\0');               // flags: a new packet
    page += std::string(8, '\0');               // granule position
    page += file.substr(14, 4);                 // serial number of the stream
    page += std::string("\x02\x00\x00\x00", 4); // page number
    page += std::string(4, '\0');               // checksum
    page += std::string(1, '\x28');             // 40 segments
    page += std::string(40, '\xFF');            // each of 255 bytes: the packet goes on
    page += std::string(std::size_t{40} * 255, '\x55');
    return file + page;
}

} // namespace

TEST_CASE("a stream with a packet larger than two blocks ends") {
    StreamHost streamed("big.ogg", file_with_a_large_packet(), "");
    streamed.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    streamed.desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    REQUIRE(streamed.start());
    const rkau_instance instance = streamed.play("stream");
    for (int step = 0; step < 3; ++step) {
        streamed.update();
        CHECK(peak(render(streamed.context, 1024)) == 0.0F);
    }
    CHECK(rkau_instance_stop(streamed.context, instance, 0.0F) == RKAU_ERROR_STALE_HANDLE);
    CHECK(underruns(streamed.context) == 0);
}

TEST_CASE("a stream waits for all first blocks before it starts") {
    StreamHost streamed("sweep.ogg", rakit::test::golden_bytes("input_vorbis_sweep_mono.ogg"), "");
    streamed.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    streamed.host.streams.set_mode(MemoryStreams::Mode::deferred);
    REQUIRE(streamed.start());
    streamed.play("stream");
    streamed.update();
    // The first block has the headers, but the blocks after it are late.
    CHECK(streamed.host.streams.complete_reads(1) == 1);
    for (int step = 0; step < 4; ++step) {
        streamed.update();
        CHECK(peak(render(streamed.context, 4096)) == 0.0F);
    }
    CHECK(underruns(streamed.context) == 0);
    streamed.host.streams.complete_reads();
    streamed.update();
    CHECK(peak(render(streamed.context, 4096)) > 0.1F);
}

// The headers of the loop fixture have 4376 bytes: the first block holds
// only header bytes, and the next pass must read into it again.
TEST_CASE("a looped stream whose headers fill more than one block loops with no gap") {
    const std::string file = rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg");
    StreamHost streamed("loop.ogg", file, "loop = true");
    streamed.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    streamed.desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    REQUIRE(streamed.start());
    StreamHost memory("loop.ogg", file, "loop = true");
    REQUIRE(memory.start());
    const std::vector<float> stream = play_and_render(streamed, "stream", 60000);
    const std::vector<float> compressed = play_and_render(memory, "memory", 60000);
    CHECK(max_difference(stream, compressed) <= tolerance);
    CHECK(underruns(streamed.context) == 0);
}

// Each pass of this looped file is one block, which no other block checks:
// the voice must check the size of the block that it plays.
TEST_CASE("a short read of a block that holds a whole pass stops the sound of the stream") {
    StreamHost streamed("loop.ogg", rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg"),
                        "loop = true");
    REQUIRE(streamed.start());
    const rkau_instance instance = streamed.play("stream");
    streamed.update();
    CHECK(peak(render(streamed.context, 4800)) > 0.1F);
    streamed.host.streams.short_reads(true);
    for (int step = 0; step < 20; ++step) {
        streamed.update();
        render(streamed.context, 4800);
    }
    CHECK(rkau_instance_stop(streamed.context, instance, 0.0F) == RKAU_ERROR_STALE_HANDLE);
    CHECK(streamed.host.streams.open_streams() == 0);
}

// A WAV stream at a high data rate runs out of its blocks in the middle of a
// render block while it fades out.
TEST_CASE("a fade out that meets a late block in the middle of a render block ends in time") {
    std::vector<double> values;
    values.reserve(std::size_t{2} * 48000);
    for (int index = 0; index < 2 * 48000; ++index) {
        values.push_back(0.4 * std::sin(index * 0.01));
    }
    const std::string wav = rakit::test::make_wav(
        rakit::test::WavSpec{.encoding = rakit::test::WavEncoding::pcm24, .channel_count = 2},
        values);
    StreamHost streamed("a.wav", wav, "");
    streamed.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    streamed.desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    streamed.host.streams.set_mode(MemoryStreams::Mode::deferred);
    REQUIRE(streamed.start());
    const rkau_instance instance = streamed.play("stream");
    streamed.update();
    streamed.host.streams.complete_reads();
    streamed.update();
    // A stop with a fade of 0.1 seconds (4800 frames). The three blocks hold
    // about 2000 frames, and the disk completes no more reads.
    CHECK(rkau_instance_stop(streamed.context, instance, 0.1F) == RKAU_OK);
    streamed.update();
    CHECK(peak(render(streamed.context, 4800)) > 0.0F);
    CHECK(underruns(streamed.context) == 1);
    streamed.update();
    CHECK(rkau_instance_stop(streamed.context, instance, 0.0F) == RKAU_ERROR_STALE_HANDLE);
}

// A play or a stop could stop the instance whose stream the library opens or
// closes at that time.
TEST_CASE("a stream callback cannot play or stop an instance") {
    TestHost host;
    ReentrantStreams streams;
    const rkau_event_id event_id = start_reentrant(host, streams);
    REQUIRE(event_id != 0);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(streams.context, event_id, &instance) == RKAU_OK);
    streams.play_event = event_id;
    streams.stop_instance = instance;
    REQUIRE(rkau_context_update(streams.context, 0.0F) == RKAU_OK);
    render(streams.context, 13000);
    REQUIRE(rkau_context_update(streams.context, 0.0F) == RKAU_OK);
    CHECK(streams.plays.size() >= 3);
    CHECK(streams.stops.size() >= 3);
    CHECK(all_refused(streams.plays));
    CHECK(all_refused(streams.stops));
    streams.play_event = 0;
    streams.stop_instance = 0;
    CHECK(rkau_context_destroy(streams.context) == RKAU_OK);
    CHECK(host.allocator.live_allocations() == 0);
}

// A change of the listener or of a place during a change of the instances
// would change a voice in the middle of the change, as a parameter does.
TEST_CASE("a stream callback cannot set the listener or the place of an instance") {
    TestHost host;
    ReentrantStreams streams;
    const rkau_event_id event_id = start_reentrant(host, streams);
    REQUIRE(event_id != 0);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(streams.context, event_id, &instance) == RKAU_OK);
    streams.stop_instance = instance;
    streams.set_places = true;
    REQUIRE(rkau_context_update(streams.context, 0.0F) == RKAU_OK);
    render(streams.context, 13000);
    REQUIRE(rkau_context_update(streams.context, 0.0F) == RKAU_OK);
    CHECK(streams.places.size() >= 4);
    CHECK(all_refused(streams.places));
    streams.set_places = false;
    streams.stop_instance = 0;
    CHECK(rkau_context_destroy(streams.context) == RKAU_OK);
    CHECK(host.allocator.live_allocations() == 0);
}

// A set of a parameter of an instance whose stream the library opens or
// closes at that time would change the voice in the middle of the change.
TEST_CASE("a stream callback cannot set a game parameter") {
    TestHost host;
    ReentrantStreams streams;
    const rkau_event_id event_id = start_reentrant(host, streams);
    REQUIRE(event_id != 0);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(streams.context, event_id, &instance) == RKAU_OK);
    rkau_param_id param = 0;
    REQUIRE(rkau_param_find(streams.context, "p", 1, &param) == RKAU_OK);
    streams.play_event = event_id;
    streams.stop_instance = instance;
    streams.set_param = param;
    REQUIRE(rkau_context_update(streams.context, 0.0F) == RKAU_OK);
    render(streams.context, 13000);
    REQUIRE(rkau_context_update(streams.context, 0.0F) == RKAU_OK);
    CHECK(streams.sets.size() >= 4);
    CHECK(all_refused(streams.sets));
    streams.set_param = 0;
    // Outside a callback, the same sets work.
    CHECK(rkau_event_set_param(streams.context, event_id, param, 1.0F) == RKAU_OK);
    // The instance can have ended with its stream.
    const rkau_result outside = rkau_instance_set_param(streams.context, instance, param, 1.0F);
    CHECK((outside == RKAU_OK || outside == RKAU_ERROR_STALE_HANDLE));
    streams.play_event = 0;
    streams.stop_instance = 0;
    CHECK(rkau_context_destroy(streams.context) == RKAU_OK);
}

namespace {

// The ADPCM fixture with the step index of the left channel of its third
// block set to `step_index`.
std::string adpcm_with_step_index(std::uint8_t step_index) {
    std::string bytes = rakit::test::golden_bytes("input_adpcm_loop_stereo.wav");
    const std::size_t samples = bytes.find("data") + 8;
    bytes[samples + (std::size_t{2} * 512) + 2] = static_cast<char>(step_index);
    return bytes;
}

// A mono IMA ADPCM WAV file with two silent blocks of `block_align` bytes.
std::string adpcm_with_block_align(std::uint32_t block_align) {
    std::string format;
    for (const std::uint32_t value : {0x11U, 1U}) {
        rakit::test::append_u16(format, value);
    }
    rakit::test::append_u32(format, 48000);
    rakit::test::append_u32(format, 24000);
    rakit::test::append_u16(format, block_align);
    rakit::test::append_u16(format, 4);
    rakit::test::append_u16(format, 2);
    rakit::test::append_u16(format, 1 + ((block_align - 4) * 2));
    std::string bytes = "RIFF";
    rakit::test::append_u32(bytes, 0);
    bytes += "WAVEfmt ";
    rakit::test::append_u32(bytes, static_cast<std::uint32_t>(format.size()));
    bytes += format + "data";
    rakit::test::append_u32(bytes, block_align * 2);
    // Each nibble 7: the samples go up to the highest value.
    for (int block = 0; block < 2; ++block) {
        bytes += std::string(4, '\0');
        bytes += std::string(block_align - 4, '\x77');
    }
    rakit::test::set_riff_size(bytes);
    return bytes;
}

} // namespace

TEST_CASE("an adpcm stream with small blocks plays the same samples as the compressed sound") {
    for (const std::string_view settings : {"", "loop = true"}) {
        const std::string bytes = rakit::test::golden_bytes("input_adpcm_loop_stereo.wav");
        StreamHost streamed("line.wav", bytes, settings);
        streamed.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
        streamed.desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
        REQUIRE(streamed.start());
        StreamHost memory("line.wav", bytes, settings);
        REQUIRE(memory.start());
        const std::vector<float> from_stream = play_and_render(streamed, "stream", 18000);
        const std::vector<float> from_memory = play_and_render(memory, "memory", 18000);
        CHECK(peak(from_stream) > 0.4F);
        CHECK(max_difference(from_stream, from_memory) <= tolerance);
        CHECK(underruns(streamed.context) == 0);
    }
}

TEST_CASE("an adpcm stream plays a step index above 88 as 88, which the memory modes refuse") {
    StreamHost broken("line.wav", adpcm_with_step_index(120), "");
    REQUIRE(broken.start());
    CHECK(broken.host.diagnostics.text().contains(
        "a block of the IMA ADPCM samples has a step index above 88"));
    StreamHost highest("line.wav", adpcm_with_step_index(88), "");
    REQUIRE(highest.start());
    const std::vector<float> from_stream = play_and_render(broken, "stream", 6000);
    const std::vector<float> wanted = play_and_render(highest, "memory", 6000);
    CHECK(peak(wanted) > 0.4F);
    CHECK(max_difference(from_stream, wanted) <= tolerance);
}

TEST_CASE("an adpcm stream with a block larger than two stream blocks ends") {
    // The memory modes play the file.
    StreamHost in_memory("big.wav", adpcm_with_block_align(12000), "");
    REQUIRE(in_memory.start());
    CHECK(peak(play_and_render(in_memory, "memory", 1024)) > 0.5F);

    StreamHost streamed("big.wav", adpcm_with_block_align(12000), "");
    streamed.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    streamed.desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    REQUIRE(streamed.start());
    const rkau_instance instance = streamed.play("stream");
    for (int step = 0; step < 3; ++step) {
        streamed.update();
        CHECK(peak(render(streamed.context, 1024)) == 0.0F);
    }
    CHECK(rkau_instance_stop(streamed.context, instance, 0.0F) == RKAU_ERROR_STALE_HANDLE);
    CHECK(underruns(streamed.context) == 0);
}

namespace {

// The ADPCM fixture with no "fact" chunk, and its data chunk cut to 11
// blocks and 100 bytes, with a cue chunk after it.
std::string cut_adpcm_with_cue() {
    std::string bytes = rakit::test::golden_bytes("input_adpcm_loop_stereo.wav");
    bytes.replace(bytes.find("fact"), 4, "junk");
    const std::size_t data = bytes.find("data");
    const std::uint32_t data_size = (11 * 512) + 100;
    bytes.resize(data + 8 + data_size);
    for (std::size_t index = 0; index < 4; ++index) {
        bytes[data + 4 + index] = static_cast<char>((data_size >> (8U * index)) & 0xFFU);
    }
    bytes += "cue ";
    rakit::test::append_u32(bytes, 4);
    rakit::test::append_u32(bytes, 0);
    rakit::test::set_riff_size(bytes);
    return bytes;
}

} // namespace

TEST_CASE("an adpcm stream that ends in a part of a block plays it, also when looped") {
    for (const std::string_view settings : {"", "loop = true"}) {
        StreamHost streamed("line.wav", cut_adpcm_with_cue(), settings);
        streamed.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
        streamed.desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
        REQUIRE(streamed.start());
        StreamHost memory("line.wav", cut_adpcm_with_cue(), settings);
        REQUIRE(memory.start());
        CHECK(memory.host.diagnostics.text().empty());
        const std::vector<float> from_stream = play_and_render(streamed, "stream", 18000);
        const std::vector<float> from_memory = play_and_render(memory, "memory", 18000);
        // 11 blocks of 505 frames, and 1 + 11 groups of 8 frames.
        const std::size_t frames = (11 * 505) + 1 + (11 * 8);
        CHECK(peak(std::vector<float>(
                  from_memory.begin() + static_cast<std::ptrdiff_t>((frames - 100) * 2),
                  from_memory.begin() + static_cast<std::ptrdiff_t>(frames * 2))) > 0.1F);
        CHECK(max_difference(from_stream, from_memory) <= tolerance);
    }
}

namespace {

// The blocks of the ADPCM fixture three times, with no "fact" chunk: 36
// blocks of 512 bytes from file offset 60, so that blocks go across the
// ends of stream blocks of 4096 bytes.
std::string long_adpcm() {
    std::string bytes = rakit::test::golden_bytes("input_adpcm_loop_stereo.wav");
    bytes.replace(bytes.find("fact"), 4, "junk");
    const std::size_t data = bytes.find("data");
    const std::string samples = bytes.substr(data + 8);
    bytes.resize(data + 4);
    rakit::test::append_u32(bytes, static_cast<std::uint32_t>(samples.size() * 3));
    bytes += samples + samples + samples;
    rakit::test::set_riff_size(bytes);
    return bytes;
}

} // namespace

TEST_CASE("an adpcm stream waits for a late block in the middle of an adpcm block") {
    StreamHost streamed("line.wav", long_adpcm(), "");
    streamed.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    streamed.desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    streamed.host.streams.set_mode(MemoryStreams::Mode::deferred);
    REQUIRE(streamed.start());
    const rkau_instance instance = streamed.play("stream");
    std::vector<float> played;
    for (int step = 0; step < 60; ++step) {
        streamed.update();
        // The disk completes the first reads, then no read until step 30:
        // the stream waits in the middle of an ADPCM block.
        if (step < 2 || step >= 30) {
            streamed.host.streams.complete_reads();
        }
        const std::vector<float> block = render(streamed.context, 1024);
        if (peak(block) > 0.0F) {
            played.insert(played.end(), block.begin(), block.end());
        }
        if (step == 29) {
            rkau_instance_state state = RKAU_INSTANCE_STATE_ENDED;
            CHECK(rkau_instance_get_state(streamed.context, instance, &state) == RKAU_OK);
            CHECK(state == RKAU_INSTANCE_STATE_PLAYING);
        }
    }
    CHECK(underruns(streamed.context) == 1);
    // A late block delays the sound, it does not drop it.
    REQUIRE(played.size() >= std::size_t{18180} * 2);
    CHECK(peak(std::vector<float>(played.begin() + (std::ptrdiff_t{16000} * 2),
                                  played.begin() + (std::ptrdiff_t{18000} * 2))) > 0.4F);
}

TEST_CASE("an adpcm stream with a block larger than one stream block plays nothing") {
    for (const std::uint32_t block_align : {4100U, 6000U}) {
        StreamHost streamed("big.wav", adpcm_with_block_align(block_align), "");
        streamed.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
        streamed.desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
        REQUIRE(streamed.start());
        const rkau_instance instance = streamed.play("stream");
        for (int step = 0; step < 3; ++step) {
            streamed.update();
            CHECK(peak(render(streamed.context, 1024)) == 0.0F);
        }
        CHECK(rkau_instance_stop(streamed.context, instance, 0.0F) == RKAU_ERROR_STALE_HANDLE);
    }
    // A block of one stream block plays.
    StreamHost fits("fits.wav", adpcm_with_block_align(RKAU_MIN_STREAM_BLOCK_SIZE), "");
    fits.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    fits.desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    REQUIRE(fits.start());
    CHECK(peak(play_and_render(fits, "stream", 4096)) > 0.5F);
}

// A volume change that comes while a stream has no data moves its ramp in
// the silence, as the fades do: the sound comes back at the new volume.
TEST_CASE("a parameter change during a stream underrun ramps in the silence") {
    // A float WAV of 2 seconds at 0.5, a stereo frame of 8 bytes.
    const std::string wav = rakit::test::make_wav(
        rakit::test::WavSpec{.encoding = rakit::test::WavEncoding::float32, .channel_count = 2},
        std::vector<double>(std::size_t{2} * 2 * 48000, 0.5));
    StreamHost streamed("a.wav", wav,
                        "loop = true\nparams.p = { range = [0, 1] }\n"
                        "curves = [{ param = 'p', target = 'volume_db', "
                        "points = [[0, -6], [1, 0]] }]");
    streamed.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    streamed.desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    streamed.host.streams.set_mode(MemoryStreams::Mode::deferred);
    REQUIRE(streamed.start());
    const rkau_instance instance = streamed.play("stream");
    streamed.update();
    streamed.host.streams.complete_reads();
    streamed.update();
    const auto quiet = static_cast<float>(0.5 * std::pow(10.0, -6.0 / 20.0));
    CHECK(std::fabs(render(streamed.context, 64)[0] - quiet) < 1e-6F);
    // No more reads: the ring runs out, and the stream waits.
    render(streamed.context, 4096);
    REQUIRE(underruns(streamed.context) == 1);
    rkau_param_id param = 0;
    REQUIRE(rkau_param_find(streamed.context, "p", 1, &param) == RKAU_OK);
    REQUIRE(rkau_instance_set_param(streamed.context, instance, param, 1.0F) == RKAU_OK);
    streamed.update();
    // 512 silent frames: more than the 240 frames of the ramp.
    CHECK(peak(render(streamed.context, 512)) == 0.0F);
    streamed.host.streams.complete_reads();
    streamed.update();
    CHECK(std::fabs(render(streamed.context, 64)[0] - 0.5F) < 1e-6F);
}
