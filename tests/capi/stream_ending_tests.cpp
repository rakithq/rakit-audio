// Tests of the ending of a stream that the host reads late, that another play
// shares or whose file changed (docs/adr/0025-loop-ending.md).
#include "byte_decoder.hpp"
#include "golden_audio.hpp"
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
#include <functional>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::byte_file;
using rakit::test::ByteDecoder;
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
    constexpr std::ptrdiff_t ending = 60000;
    CHECK(max_difference({played.begin(), played.begin() + kept},
                         {whole.begin() + ending, whole.begin() + ending + kept}) <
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
    CHECK(max_difference(played, {whole.begin() + 120000, whole.end()}) < range_tolerance);
    static_cast<void>(range.render(1));
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
}

TEST_CASE("stream ending: the first play starts at a position and has its ending") {
    if ((rkau_get_build_options() & RKAU_BUILD_OPTION_VORBIS) == 0) {
        return;
    }
    const PlayedLoop loop{.start = 24000, .end = 96000};
    // The large blocks have the whole file.
    for (const bool small : {false, true}) {
        for (const std::size_t first : {0U, 12001U, 50000U, 95000U}) {
            const RangeContext range(
                "music.ogg", golden_bytes("input_vorbis_intro_loop.ogg"),
                loop_settings("stream", loop),
                [small](rkau_context_desc& desc) {
                    if (small) {
                        small_blocks(desc);
                    }
                },
                no_change);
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
}

namespace {

// Lets a read fail after `updates` updates of a play, and ends its loop. Gives
// true when it had no ending.
bool ends_with_failed_read(int updates) {
    const PlayedLoop loop{.start = 1000, .end = 60000};
    RangeContext range("flat.wav", flat_wav(0.5, 1, 90000, 1000, 60000),
                       now_settings("stream", loop, "0"));
    CHECK(range.ok());
    range.host.streams.set_mode(MemoryStreams::Mode::deferred);
    rkau_instance instance = 0;
    CHECK(rkau_event_play(range.context, range.event(), &instance) == RKAU_OK);
    for (int count = 0; count < updates; ++count) {
        range.update();
    }
    range.host.streams.fail_reads(true);
    range.update();
    range.host.streams.fail_reads(false);
    range.settle();
    if (range.state(instance) != RKAU_INSTANCE_STATE_PLAYING) {
        return false;
    }
    static_cast<void>(range.render(1024));
    static_cast<void>(rkau_instance_end_loop(range.context, instance));
    range.update();
    for (const float sample : range.render(8192)) {
        CHECK((sample == 0.0F || std::abs(sample - 0.5F) < 1e-3F));
    }
    return range.state(instance) == RKAU_INSTANCE_STATE_ENDED;
}

} // namespace

TEST_CASE("stream ending: a play whose host cannot read the ending has none of it") {
    // The start of a play needs fewer reads than the ending, so one of these
    // plays starts and has no ending.
    int silent = 0;
    for (int updates = 1; updates < 16; ++updates) {
        silent += ends_with_failed_read(updates) ? 1 : 0;
    }
    CHECK(silent > 0);
}

namespace {

// Starts two plays, and stops the first one after `updates` updates: the
// second one still gets its ending.
void check_other_play(int updates) {
    const PlayedLoop loop{.start = 6000, .end = 30000};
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
    REQUIRE(rkau_instance_stop(range.context, first, 0.0F) == RKAU_OK);
    range.settle();
    CHECK(rkau_instance_end_loop(range.context, second) == RKAU_OK);
    range.update();
    CHECK(max_difference(range.render(48000), played_to_end(whole, loop, 0, 48000)) <
          range_tolerance);
    static_cast<void>(range.render(1));
    CHECK(range.state(second) == RKAU_INSTANCE_STATE_ENDED);
}

} // namespace

TEST_CASE("stream ending: a play waits for another one that keeps the ending") {
    for (int updates = 0; updates < 12; ++updates) {
        check_other_play(updates);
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
    const std::vector<std::string> others = {
        flat_wav(0.0, 1, 96000, 1000, 30000),
        flat_wav(0.0, 2, 96000, 1000, 40000),
        flat_wav(0.0, 1, 97000, 1000, 40000),
    };
    for (const std::string& other : others) {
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
    CHECK(range.host.streams.total_reads() - before <= (54000 - small_kept_frames + 1023) / 1024);
}

namespace {

// Loads an event with a looped stream, or loads its sound again, with
// `allocations` allocations that work. Gives true when that was enough.
bool loads_with_allocations(bool reload, std::size_t allocations) {
    const std::string events = "[events.music]\nsounds = ['music.wav']\n" +
                               loop_settings("stream", {.start = 6000, .end = 30000});
    rakit::test::TestHost host;
    host.files.add("events.toml", events);
    host.streams.add("music.wav", ramp_wav(48000));
    host.files.add("music.wav", ramp_wav(48000));
    rkau_result result = RKAU_OK;
    {
        const rakit::test::TestContext context(host);
        CHECK(context.ok());
        if (reload) {
            CHECK(rkau_event_file_load(context.get(), "events.toml", 11) == RKAU_OK);
        }
        const std::size_t before = host.allocator.live_bytes(RKAU_MEMORY_TAG_SOUND);
        host.allocator.fail_after(allocations);
        result = reload ? rkau_file_changed(context.get(), "music.wav", 9)
                        : rkau_event_file_load(context.get(), "events.toml", 11);
        host.allocator.fail_after(1000000);
        if (result != RKAU_OK) {
            CHECK(result == RKAU_ERROR_OUT_OF_MEMORY);
            CHECK(host.allocator.live_bytes(RKAU_MEMORY_TAG_SOUND) == before);
        }
    }
    CHECK(host.allocator.live_allocations() == 0);
    return result == RKAU_OK;
}

} // namespace

TEST_CASE("stream ending: a load and a reload that run out of memory keep nothing") {
    for (const bool reload : {false, true}) {
        std::size_t allocations = 0;
        while (allocations < 100 && !loads_with_allocations(reload, allocations)) {
            ++allocations;
        }
        // The kept samples and their record are two of them.
        CHECK(allocations > 2);
        CHECK(allocations < 100);
    }
}

namespace {

// Plays a loop of a file with 600 broken bytes from `percent` percent on.
void check_damage(std::size_t percent) {
    const PlayedLoop loop{.start = 24000, .end = 96000};
    std::string bytes = golden_bytes("input_vorbis_intro_loop.ogg");
    const std::size_t damage = bytes.size() * percent / 100;
    std::fill_n(bytes.begin() + static_cast<std::ptrdiff_t>(damage), 600, '\0');
    const RangeContext range("music.ogg", bytes, loop_settings("stream", loop));
    REQUIRE(range.ok());
    const std::vector<float> whole = range.whole(96000);
    // Also the play after one that found the damage.
    for (int count = 0; count < 2; ++count) {
        const std::size_t first = count == 0 ? 0 : 50000;
        const rkau_instance instance = range.play_at(static_cast<double>(first) / 48000.0);
        CHECK(max_difference(range.render(100000), played_part(whole, first, 100000, loop)) <
              range_tolerance);
        CHECK(range.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
        REQUIRE(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
        range.update();
        static_cast<void>(range.render(72000 + 24001));
        CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
    }
}

} // namespace

TEST_CASE("stream ending: damage after the loop costs only the ending") {
    if ((rkau_get_build_options() & RKAU_BUILD_OPTION_VORBIS) == 0) {
        return;
    }
    for (const std::size_t percent : {84U, 86U, 90U}) {
        check_damage(percent);
    }
}

namespace {

// Renders while the host completes `reads` reads and then no more.
void render_with_reads(RangeContext& range, std::size_t reads) {
    std::vector<float> block(512);
    std::size_t done = 0;
    for (int count = 0; count < 80; ++count) {
        rkau_context_update(range.context, 0.0F);
        if (done < reads) {
            done += range.host.streams.complete_reads(1);
        }
        rkau_context_render(range.context, block.data(), 256);
    }
    rkau_context_update(range.context, 0.0F);
}

// Plays a loop at four times the speed until the host is late after `reads`
// reads, ends the loop there, and checks that the position and the end fit
// together. Gives the frame where the host was late.
std::size_t check_late_exit(const std::string& name, const std::string& bytes,
                            const std::function<void(rkau_context*)>& opened, std::size_t reads) {
    const PlayedLoop loop{.start = 6000, .end = 30000};
    RangeContext range(name, bytes, loop_settings("stream", loop) + "\npitch_semitones = 24",
                       small_blocks, opened);
    CHECK(range.ok());
    // Another play gets the start of the ending first.
    static_cast<void>(rkau_instance_stop(range.context, range.play_at(0.0), 0.0F));
    range.settle();
    range.host.streams.set_mode(MemoryStreams::Mode::deferred);
    rkau_instance instance = 0;
    CHECK(rkau_event_play(range.context, range.event(), &instance) == RKAU_OK);
    render_with_reads(range, reads);
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
    const auto place = static_cast<std::size_t>(std::lround(range.position(instance) * 48000));
    CHECK(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
    range.settle();
    const std::size_t left = ((loop.end - place) + 18000) / 4;
    static_cast<void>(range.render(left - 2));
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(range.position(instance) * 48000 > 47900.0);
    static_cast<void>(range.render(4));
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
    return place;
}

void check_late_exits(const std::string& name, const std::string& bytes,
                      const std::function<void(rkau_context*)>& opened) {
    int stops_at_start = 0;
    for (std::size_t reads = 4; reads < 64; ++reads) {
        stops_at_start += check_late_exit(name, bytes, opened, reads) == 6000 ? 1 : 0;
    }
    CHECK(stops_at_start > 0);
}

} // namespace

TEST_CASE("stream ending: a host that is late at the loop end loses no place of the sound") {
    // The voice can stop exactly at the end of a pass, before the source has a
    // frame of the next one.
    check_late_exits("ramp.wav", ramp_wav(48000), no_change);
    // The pass of a plug-in has more bytes after its last frame.
    ByteDecoder decoder;
    check_late_exits("sound.tst", byte_file(48000),
                     [&decoder](rkau_context* context) { decoder.add_to(context); });
}

TEST_CASE("stream ending: a stream of an unknown length tells its position at its end") {
    ByteDecoder decoder;
    decoder.hides_frame_count = true;
    const RangeContext range(
        "sound.tst", byte_file(48000), now_settings("stream", {.start = 6000, .end = 30000}, "0"),
        [](rkau_context_desc&) {}, [&decoder](rkau_context* context) { decoder.add_to(context); });
    const rkau_instance instance = range.play_at(0.0);
    static_cast<void>(range.render(512));
    REQUIRE(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
    range.update();
    static_cast<void>(range.render(1000));
    CHECK(range.position(instance) == 31000.0 / 48000.0);
    static_cast<void>(range.render(16999));
    // The last frame and one more, with no update after them.
    std::vector<float> rest(4);
    CHECK(rkau_context_render(range.context, rest.data(), 2) == RKAU_OK);
    CHECK(range.position(instance) == 1.0);
}

namespace {

// A play at four times the speed whose host is late near a loop end.
struct LatePlay {
    PlayedLoop loop;
    std::size_t first = 0;
    // The frames of one render, and the renders until the host is late.
    std::uint32_t size = 64;
    int renders = 0;
};

// Ends the loop of a play that waits for the host, and checks that the frames
// from its position to the end play.
void check_dry_exit(const std::string& bytes, const LatePlay& play) {
    RangeContext range("line.wav", bytes,
                       loop_settings("stream", play.loop) + "\npitch_semitones = 24", small_blocks,
                       no_change);
    REQUIRE(range.ok());
    range.host.streams.set_mode(MemoryStreams::Mode::deferred);
    const rkau_instance instance = range.play_at(static_cast<double>(play.first) / 48000.0);
    std::vector<float> block(std::size_t{play.size} * 2);
    for (int count = 0; count < play.renders + 80; ++count) {
        rkau_context_render(range.context, block.data(), play.size);
        rkau_context_update(range.context, 0.0F);
        if (count < play.renders) {
            range.host.streams.complete_reads();
        }
    }
    const auto place = static_cast<std::size_t>(std::lround(range.position(instance) * 48000));
    CHECK(place == play.loop.start);
    REQUIRE(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
    range.settle();
    static_cast<void>(range.render(((48000 - place) / 4) - 2));
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
    static_cast<void>(range.render(4));
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
}

} // namespace

TEST_CASE("stream ending: a voice that waits just before the loop end keeps its pass") {
    // The source stops some frames before the loop end, and one step of the
    // voice goes over it.
    for (const std::size_t more : {1U, 2U, 3U}) {
        check_dry_exit(
            ramp_wav(48000),
            {.loop = {.start = 6000, .end = 22528 + more}, .first = more, .renders = 78});
    }
    // The next pass of an IMA ADPCM file starts before the loop start.
    check_dry_exit(rakit::test::adpcm_wav(48000),
                   {.loop = {.start = 3858, .end = 17750}, .first = 2, .size = 61, .renders = 72});
}

TEST_CASE("stream ending: a stream of an unknown length tells its position in a crossfade") {
    ByteDecoder decoder;
    decoder.hides_frame_count = true;
    const RangeContext range(
        "sound.tst", byte_file(80000), now_settings("stream", {.start = 6000, .end = 30000}, "0.5"),
        [](rkau_context_desc&) {}, [&decoder](rkau_context* context) { decoder.add_to(context); });
    const rkau_instance instance = range.play_at(0.0);
    // One pass and a part of the next one.
    static_cast<void>(range.render(40000));
    REQUIRE(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
    range.update();
    for (const std::size_t played : {4800U, 9600U, 14400U, 19200U, 24000U, 28800U}) {
        static_cast<void>(range.render(4800));
        CHECK(std::abs((range.position(instance) * 48000) - static_cast<double>(30000 + played)) <
              0.5);
    }
}

TEST_CASE("stream ending: a whole file of an unknown length tells its position in its last pass") {
    ByteDecoder decoder;
    decoder.hides_frame_count = true;
    const RangeContext range(
        "sound.tst", byte_file(30000), "load = 'stream'\nloop = true", [](rkau_context_desc&) {},
        [&decoder](rkau_context* context) { decoder.add_to(context); });
    const rkau_instance instance = range.play_at(0.0);
    static_cast<void>(range.render(70000));
    REQUIRE(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
    range.update();
    static_cast<void>(range.render(5000));
    CHECK(range.position(instance) == 15000.0 / 48000.0);
    static_cast<void>(range.render(14999));
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
    static_cast<void>(range.render(1));
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
}
