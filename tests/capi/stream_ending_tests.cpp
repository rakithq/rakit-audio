// Tests of the ending of a stream that the host reads late, that another play
// shares or whose file changed (docs/adr/0025-loop-ending.md).
#include "byte_decoder.hpp"
#include "golden_audio.hpp"
#include "golden_wav.hpp"
#include "loop_ending.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_test.hpp"
#include "range_context.hpp"
#include "test_host.hpp"
#include "wav_bytes.hpp"
#include "wav_chunks.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::byte_file;
using rakit::test::ByteDecoder;
using rakit::test::check_ending;
using rakit::test::golden_bytes;
using rakit::test::loop_chunk;
using rakit::test::loop_settings;
using rakit::test::make_wav;
using rakit::test::max_difference;
using rakit::test::MemoryStreams;
using rakit::test::no_change;
using rakit::test::now_settings;
using rakit::test::play_and_end;
using rakit::test::played_part;
using rakit::test::played_to_end;
using rakit::test::PlayedLoop;
using rakit::test::ramp_wav;
using rakit::test::range_tolerance;
using rakit::test::RangeContext;
using rakit::test::small_blocks;
using rakit::test::WavEncoding;
using rakit::test::with_chunks;

namespace {

// The frames of a mono sound that the default ring keeps in memory, and the
// small one of small_blocks().
constexpr std::size_t kept_frames = 40960;
constexpr std::size_t small_kept_frames = 3072;

float largest(const std::vector<float>& samples) {
    float peak = 0.0F;
    for (const float sample : samples) {
        peak = std::max(peak, std::abs(sample));
    }
    return peak;
}

// A 16-bit WAV file whose samples all have one value, with a loop in its
// "smpl" chunk.
std::string flat_wav(double value, std::uint32_t channels, std::size_t samples,
                     std::uint32_t loop_start, std::uint32_t loop_end) {
    return with_chunks(make_wav({.encoding = WavEncoding::pcm16, .channel_count = channels},
                                std::vector<double>(samples, value)),
                       loop_chunk({{.start = loop_start, .last = loop_end - 1}}));
}

std::uint64_t sound_bytes(const RangeContext& range) {
    rkau_debug_memory memory{};
    memory.struct_size = sizeof(memory);
    CHECK(rkau_debug_get_memory(range.context, RKAU_MEMORY_TAG_SOUND, &memory) == RKAU_OK);
    return memory.current_bytes;
}

} // namespace

TEST_CASE("stream ending: the ring plays nothing old while the update is late") {
    const PlayedLoop loop{.start = 6000, .end = 30000};
    const RangeContext range("ramp.wav", ramp_wav(144000), now_settings("stream", loop, "0"));
    REQUIRE(range.ok());
    const std::vector<float> whole = range.whole(144000);
    const rkau_instance instance = range.play_at(0.0);
    static_cast<void>(range.render(8192));
    REQUIRE(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
    range.update();
    // No update from here on, so the ring does not get the rest.
    std::vector<float> played((kept_frames + 2048) * 2);
    for (std::size_t frame = 0; frame < kept_frames + 2048; frame += 256) {
        rkau_context_render(range.context, played.data() + (frame * 2), 256);
    }
    const auto kept = static_cast<std::ptrdiff_t>((kept_frames - 256) * 2);
    CHECK(max_difference({played.begin(), played.begin() + kept},
                         {whole.begin() + (30000 * 2), whole.begin() + (30000 * 2) + kept}) <
          range_tolerance);
    CHECK(largest({played.begin() + kept + 512, played.end()}) == 0.0F);
    range.settle();
    static_cast<void>(range.render(144000 - 30000));
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
}

TEST_CASE("stream ending: the ring waits for the reads that the host has") {
    const PlayedLoop loop{.start = 6000, .end = 60000};
    RangeContext range("ramp.wav", ramp_wav(144000), now_settings("stream", loop, "0"));
    REQUIRE(range.ok());
    const std::vector<float> whole = range.whole(144000);
    const rkau_instance instance = range.play_at(0.0);
    range.host.streams.set_mode(MemoryStreams::Mode::deferred);
    static_cast<void>(rkau_context_update(range.context, 0.0F));
    std::vector<float> start(std::size_t{32768} * 2);
    for (std::size_t frame = 0; frame < 32768; frame += 256) {
        rkau_context_render(range.context, start.data() + (frame * 2), 256);
        rkau_context_update(range.context, 0.0F);
    }
    REQUIRE(range.host.streams.pending_reads() > 0);
    REQUIRE(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
    std::vector<float> played;
    for (int count = 0; count < 8; ++count) {
        // The host completes nothing.
        rkau_context_update(range.context, 0.0F);
        std::vector<float> block(512);
        rkau_context_render(range.context, block.data(), 256);
        played.insert(played.end(), block.begin(), block.end());
    }
    const std::vector<float> rest = range.render(84000 - 2048);
    played.insert(played.end(), rest.begin(), rest.end());
    CHECK(max_difference(played, {whole.begin() + (60000 * 2), whole.end()}) < range_tolerance);
    static_cast<void>(range.render(1));
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
}

TEST_CASE("stream ending: the first play starts at a position and has its ending") {
    if ((rkau_get_build_options() & RKAU_BUILD_OPTION_VORBIS) == 0) {
        return;
    }
    const PlayedLoop loop{.start = 24000, .end = 96000};
    for (const std::size_t first : {0U, 12001U, 50000U, 95000U}) {
        const RangeContext range("music.ogg", golden_bytes("input_vorbis_intro_loop.ogg"),
                                 loop_settings("stream", loop), small_blocks, no_change);
        REQUIRE(range.ok());
        const std::vector<float> whole = range.whole(120000);
        const rkau_instance instance = range.play_at(static_cast<double>(first) / 48000.0);
        CHECK(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
        range.update();
        CHECK(max_difference(range.render(120000 - first),
                             played_part(whole, first, 120000 - first)) < range_tolerance);
        static_cast<void>(range.render(1));
        CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
    }
}

TEST_CASE("stream ending: a play whose host cannot read the ending has none of it") {
    // The start of a play needs fewer reads than the ending, so one of these
    // plays starts and has no ending.
    int silent = 0;
    for (int updates = 1; updates < 16; ++updates) {
        const PlayedLoop loop{.start = 1000, .end = 60000};
        RangeContext range("flat.wav", flat_wav(0.5, 1, 90000, 1000, 60000),
                           now_settings("stream", loop, "0"));
        REQUIRE(range.ok());
        range.host.streams.set_mode(MemoryStreams::Mode::deferred);
        rkau_instance instance = 0;
        REQUIRE(rkau_event_play(range.context, range.event(), &instance) == RKAU_OK);
        for (int count = 0; count < updates; ++count) {
            range.update();
        }
        range.host.streams.fail_reads(true);
        range.update();
        range.host.streams.fail_reads(false);
        range.settle();
        if (range.state(instance) != RKAU_INSTANCE_STATE_PLAYING) {
            continue;
        }
        static_cast<void>(range.render(1024));
        static_cast<void>(rkau_instance_end_loop(range.context, instance));
        range.update();
        for (const float sample : range.render(8192)) {
            CHECK((sample == 0.0F || std::abs(sample - 0.5F) < 1e-3F));
        }
        silent += range.state(instance) == RKAU_INSTANCE_STATE_ENDED ? 1 : 0;
    }
    CHECK(silent > 0);
}

TEST_CASE("stream ending: a play waits for another one that keeps the ending") {
    const PlayedLoop loop{.start = 6000, .end = 30000};
    for (int updates = 0; updates < 12; ++updates) {
        RangeContext range("ramp.wav", ramp_wav(48000), loop_settings("stream", loop), small_blocks,
                           no_change);
        REQUIRE(range.ok());
        const std::vector<float> whole = range.whole(48000);
        range.host.streams.set_mode(MemoryStreams::Mode::deferred);
        rkau_instance first = 0;
        rkau_instance second = 0;
        REQUIRE(rkau_event_play(range.context, range.event(), &first) == RKAU_OK);
        REQUIRE(rkau_event_play(range.context, range.event(), &second) == RKAU_OK);
        for (int count = 0; count < updates; ++count) {
            range.update();
        }
        // The first one can stop while the second one waits for it.
        REQUIRE(rkau_instance_stop(range.context, first, 0.0F) == RKAU_OK);
        range.settle();
        CHECK(rkau_instance_end_loop(range.context, second) == RKAU_OK);
        range.update();
        CHECK(max_difference(range.render(48000), played_to_end(whole, loop, 0, 48000)) <
              range_tolerance);
        static_cast<void>(range.render(1));
        CHECK(range.state(second) == RKAU_INSTANCE_STATE_ENDED);
    }
}

TEST_CASE("stream ending: two plays at the same time read the ending once") {
    const PlayedLoop loop{.start = 6000, .end = 30000};
    const auto reads_of = [&loop](int plays) {
        RangeContext range("ramp.wav", ramp_wav(144000), loop_settings("stream", loop),
                           small_blocks, no_change);
        CHECK(range.ok());
        range.host.streams.set_mode(MemoryStreams::Mode::deferred);
        for (int count = 0; count < plays; ++count) {
            CHECK(rkau_event_play(range.context, range.event(), nullptr) == RKAU_OK);
        }
        range.settle();
        return range.host.streams.total_reads();
    };
    // The reads of the ending come once.
    CHECK(reads_of(2) < 2 * reads_of(1));
}

TEST_CASE("stream ending: a play does not get the ending of another file") {
    // The host has another file, and the game does not tell it: with other
    // loop points, with other channels, and with another size. Its samples are
    // 0, and those of the first file are not.
    const std::string file = flat_wav(0.5, 1, 96000, 1000, 40000);
    for (const std::string& other :
         {flat_wav(0.0, 1, 96000, 1000, 30000), flat_wav(0.0, 2, 96000, 1000, 40000),
          flat_wav(0.0, 1, 97000, 1000, 40000)}) {
        const RangeContext range("flat.wav", file,
                                 "load = 'stream'\nloop = true\nloop_exit = 'now'");
        REQUIRE(range.ok());
        CHECK(largest(play_and_end(range, 1024, 90000)) > 0.4F);
        range.host.streams.add("flat.wav", other);
        CHECK(largest(play_and_end(range, 1024, 90000)) == 0.0F);
    }
}

TEST_CASE("stream ending: a stream ends on time when it does not know its length") {
    // Shorter than the kept frames, as long as them, and longer.
    for (const std::size_t ending : {std::size_t{1000}, small_kept_frames, std::size_t{9000}}) {
        ByteDecoder decoder;
        const PlayedLoop loop{.start = 1000, .end = 20000};
        const RangeContext range("sound.tst", byte_file(20000 + ending),
                                 loop_settings("stream", loop), small_blocks,
                                 [&decoder](rkau_context* context) {
                                     decoder.hides_frame_count = false;
                                     decoder.add_to(context);
                                 });
        REQUIRE(range.ok());
        decoder.hides_frame_count = true;
        // The second play gets the kept frames of the first one.
        for (int count = 0; count < 2; ++count) {
            const rkau_instance instance = range.play_at(0.0);
            CHECK(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
            range.update();
            static_cast<void>(range.render(20000 + ending - 1));
            CHECK(range.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
            static_cast<void>(range.render(2));
            CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
        }
    }
}

TEST_CASE("stream ending: a stream that ends before its loop end ends its last pass") {
    // The decoder tells more frames than its file has.
    ByteDecoder decoder;
    decoder.extra_frames = 20000;
    const RangeContext range(
        "sound.tst", byte_file(30000), loop_settings("stream", {.start = 1000, .end = 40000}),
        [](rkau_context_desc&) {}, [&decoder](rkau_context* context) { decoder.add_to(context); });
    REQUIRE(range.ok());
    for (const std::size_t ended : {1024U, 50176U}) {
        static_cast<void>(play_and_end(range, ended, ended + 32000));
    }
}

TEST_CASE("stream ending: the events of a sound share the largest kept ending") {
    const PlayedLoop loop{.start = 6000, .end = 30000};
    const std::string settings = loop_settings("stream", loop);
    const std::string more = "\n[events.other]\nsounds = ['ramp.wav']\n" + settings;
    const RangeContext one("ramp.wav", ramp_wav(144000), settings);
    const RangeContext two("ramp.wav", ramp_wav(144000), settings + more);
    REQUIRE(one.ok());
    REQUIRE(two.ok());
    CHECK(sound_bytes(two) - sound_bytes(one) < 1024);

    // A loop to the end of the sound keeps nothing.
    const RangeContext no_ending("ramp.wav", ramp_wav(144000),
                                 "load = 'stream'\nloop = true\nloop_start = 6000");
    REQUIRE(no_ending.ok());
    CHECK(sound_bytes(one) - sound_bytes(no_ending) > kept_frames * sizeof(float));

    // The event "other" needs more frames than the event before it.
    const RangeContext long_fade("ramp.wav", ramp_wav(144000),
                                 settings + more + "\nloop_exit = 'now'\nloop_exit_fade = 1");
    REQUIRE(long_fade.ok());
    const std::vector<float> whole = long_fade.whole(144000);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(long_fade.context, long_fade.event("other"), &instance) == RKAU_OK);
    long_fade.settle();
    std::vector<float> played = long_fade.render(8192);
    CHECK(rkau_instance_end_loop(long_fade.context, instance) == RKAU_OK);
    long_fade.update();
    const std::vector<float> rest = long_fade.render(65536);
    played.insert(played.end(), rest.begin(), rest.end());
    CHECK(max_difference(played, rakit::test::crossed_to_end(whole, loop, 8192, 48000,
                                                             8192 + 65536)) < range_tolerance);
}

TEST_CASE("stream ending: a stream in its ending reads no more of its loop") {
    const PlayedLoop loop{.start = 6000, .end = 90000};
    const RangeContext range("ramp.wav", ramp_wav(144000), now_settings("stream", loop, "0"),
                             small_blocks, no_change);
    REQUIRE(range.ok());
    const rkau_instance instance = range.play_at(0.0);
    static_cast<void>(range.render(1024));
    REQUIRE(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
    const std::size_t before = range.host.streams.total_reads();
    range.update();
    static_cast<void>(range.render(144000 - 90000 + 1));
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
    // The rest of the file after the kept frames, in blocks of 1024 frames.
    CHECK(range.host.streams.total_reads() - before <= ((54000 - small_kept_frames) / 1024) + 3);
}
