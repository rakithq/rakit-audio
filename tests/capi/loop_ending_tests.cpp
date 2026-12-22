// Tests of the end of a loop and of the ending of a sound through the C API
// (docs/adr/0025-loop-ending.md).
#include "byte_decoder.hpp"
#include "golden_audio.hpp"
#include "golden_wav.hpp"
#include "loop_ending.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "range_context.hpp"
#include "test_host.hpp"
#include "wav_bytes.hpp"
#include "wav_chunks.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::adpcm_wav;
using rakit::test::byte_file;
using rakit::test::ByteDecoder;
using rakit::test::check_crossing;
using rakit::test::check_ending;
using rakit::test::crossed_to_end;
using rakit::test::golden_bytes;
using rakit::test::loop_settings;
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

namespace {

constexpr double rate = 48000.0;

bool has_vorbis() {
    return (rkau_get_build_options() & RKAU_BUILD_OPTION_VORBIS) != 0;
}

// The loop of input_vorbis_intro_loop.ogg.
constexpr PlayedLoop vorbis_loop{.start = 24000, .end = 96000};

// Checks both exits of a stream, with large blocks whose reads are done at
// once and with small ones whose reads take an update. `opened` can use the
// context before it loads the file, and `loaded` after it.
void check_stream(
    const std::string& name, const std::string& bytes, const PlayedLoop& loop,
    std::size_t file_frames, const std::function<void(rkau_context*)>& opened = no_change,
    const std::function<void()>& loaded = [] {}) {
    for (const bool small : {false, true}) {
        const auto prepare = [small](rkau_context_desc& desc) {
            if (small) {
                small_blocks(desc);
            }
        };
        const std::string settings = loop_settings("stream", loop);
        RangeContext last_pass(name, bytes, settings, prepare, opened);
        RangeContext at_once(name, bytes, settings + "\nloop_exit = 'now'", prepare, opened);
        if (small) {
            last_pass.host.streams.set_mode(MemoryStreams::Mode::deferred);
            at_once.host.streams.set_mode(MemoryStreams::Mode::deferred);
        }
        loaded();
        check_ending(last_pass, loop, file_frames);
        check_crossing(at_once, loop, file_frames, 480);
    }
}

// Plays a music file whose loop the game ends after `ended` frames, in each load
// mode, and compares the part from frame `first` on with a golden file.
void check_golden(const std::string& name, const std::string& bytes, std::string_view exit,
                  std::size_t ended, std::size_t first, std::string_view golden_name,
                  float tolerance) {
    const std::vector<float> golden = rakit::test::golden_audio(golden_name).samples;
    REQUIRE(!golden.empty());
    for (const std::string_view mode : {"decoded", "compressed", "stream"}) {
        const RangeContext range(name, bytes,
                                 "loop = true\nload = '" + std::string(mode) + "'\nloop_exit = '" +
                                     std::string(exit) + "'");
        REQUIRE(range.ok());
        const rkau_instance instance = range.play_at(0.0);
        std::vector<float> played = range.render(ended);
        REQUIRE(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
        range.update();
        const std::vector<float> rest = range.render(first + (golden.size() / 2) - ended);
        played.insert(played.end(), rest.begin(), rest.end());
        played.erase(played.begin(), played.begin() + static_cast<std::ptrdiff_t>(first * 2));
        CHECK(max_difference(played, golden) < tolerance);
    }
}

void check_virtual_end(std::string_view mode) {
    const PlayedLoop loop{.start = 1500, .end = 4321};
    const RangeContext range("line.wav", golden_bytes("input_adpcm_loop_stereo.wav"),
                             loop_settings(mode, loop));
    REQUIRE(range.ok());
    const std::vector<float> whole = range.whole(6000);
    rkau_bus_id master = 0;
    REQUIRE(rkau_bus_find(range.context, "master", 6, &master) == RKAU_OK);
    const rkau_instance instance = range.play_at(0.0);
    static_cast<void>(range.render(512));
    REQUIRE(rkau_bus_set_volume(range.context, master, 0.0F) == RKAU_OK);
    range.settle();
    static_cast<void>(range.render(1536));
    REQUIRE(range.state(instance) == RKAU_INSTANCE_STATE_VIRTUAL);
    REQUIRE(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
    range.update();
    // To frame 4608, which is in the ending.
    static_cast<void>(range.render(2560));
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_VIRTUAL);
    CHECK(range.position(instance) == 4608.0 / rate);
    // It sounds again in its ending, after the ramps.
    REQUIRE(rkau_bus_set_volume(range.context, master, 1.0F) == RKAU_OK);
    range.settle();
    static_cast<void>(range.render(1024));
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
    const std::vector<float> played = range.render(256);
    const std::vector<float> wanted(whole.begin() + (std::ptrdiff_t{5632} * 2),
                                    whole.begin() + (std::ptrdiff_t{5888} * 2));
    CHECK(max_difference(played, wanted) < range_tolerance);
    static_cast<void>(range.render(112));
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
}

void check_paused_end(std::string_view mode) {
    const PlayedLoop loop{.start = 1500, .end = 4321};
    const RangeContext range("line.wav", golden_bytes("input_adpcm_loop_stereo.wav"),
                             loop_settings(mode, loop));
    REQUIRE(range.ok());
    const std::vector<float> whole = range.whole(6000);
    const rkau_instance instance = range.play_at(0.0);
    static_cast<void>(range.render(2048));
    REQUIRE(rkau_instance_set_paused(range.context, instance, 1) == RKAU_OK);
    range.update();
    static_cast<void>(range.render(1024));
    const double paused_at = range.position(instance);
    REQUIRE(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
    range.update();
    static_cast<void>(range.render(9600));
    CHECK(range.position(instance) == paused_at);
    REQUIRE(rkau_instance_set_paused(range.context, instance, 0) == RKAU_OK);
    range.update();
    // The rest of the sound from there, after the ramp of the resume.
    const auto first = static_cast<std::size_t>(std::llround(paused_at * rate));
    const std::vector<float> played = range.render(6000 - first);
    const auto from = static_cast<std::ptrdiff_t>((first + 256) * 2);
    const std::vector<float> rest(played.begin() + 512, played.end());
    const std::vector<float> wanted(whole.begin() + from, whole.end());
    CHECK(max_difference(rest, wanted) < range_tolerance);
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
}

void check_virtual_exit(std::string_view mode, bool has_ending) {
    const PlayedLoop loop{.start = 1500, .end = 4321};
    const RangeContext range("line.wav", golden_bytes("input_adpcm_loop_stereo.wav"),
                             has_ending ? now_settings(mode, loop, "0.01")
                                        : "loop = true\nloop_exit = 'now'\nload = '" +
                                              std::string(mode) + "'");
    REQUIRE(range.ok());
    rkau_bus_id master = 0;
    REQUIRE(rkau_bus_find(range.context, "master", 6, &master) == RKAU_OK);
    REQUIRE(rkau_bus_set_volume(range.context, master, 0.0F) == RKAU_OK);
    range.settle();
    const rkau_instance instance = range.play_at(0.0);
    static_cast<void>(range.render(512));
    REQUIRE(range.state(instance) == RKAU_INSTANCE_STATE_VIRTUAL);
    REQUIRE(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
    range.update();
    static_cast<void>(range.render(256));
    if (has_ending) {
        CHECK(range.position(instance) == (4321.0 + 256.0) / rate);
        static_cast<void>(range.render(1423));
    }
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
}

void check_other_end(int updates, bool stops) {
    const PlayedLoop loop{.start = 6000, .end = 30000};
    RangeContext range("ramp.wav", ramp_wav(48000), loop_settings("stream", loop), small_blocks,
                       no_change);
    REQUIRE(range.ok());
    range.host.streams.set_mode(MemoryStreams::Mode::deferred);
    const rkau_event_id event = range.event();
    rkau_instance first = 0;
    REQUIRE(rkau_event_play(range.context, event, &first) == RKAU_OK);
    for (int count = 0; count < updates; ++count) {
        range.update();
    }
    if (stops) {
        CHECK(rkau_instance_stop(range.context, first, 0.0F) == RKAU_OK);
    } else {
        range.host.streams.fail_reads(true);
        range.update();
        range.host.streams.fail_reads(false);
        range.settle();
        static_cast<void>(rkau_instance_end_loop(range.context, first));
        static_cast<void>(range.render(std::size_t{3} * 48000));
        CHECK(range.state(first) == RKAU_INSTANCE_STATE_ENDED);
    }
    check_ending(range, loop, 48000);
}

void check_paused_exit(std::string_view mode) {
    const PlayedLoop loop{.start = 1500, .end = 4321};
    const RangeContext range("line.wav", golden_bytes("input_adpcm_loop_stereo.wav"),
                             now_settings(mode, loop, "0.01"));
    REQUIRE(range.ok());
    const std::vector<float> whole = range.whole(6000);
    const rkau_instance instance = range.play_at(0.0);
    static_cast<void>(range.render(2048));
    REQUIRE(rkau_instance_set_paused(range.context, instance, 1) == RKAU_OK);
    range.update();
    static_cast<void>(range.render(1024));
    const double paused_at = range.position(instance);
    REQUIRE(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
    range.update();
    static_cast<void>(range.render(1024));
    CHECK(range.position(instance) == paused_at);
    REQUIRE(rkau_instance_set_paused(range.context, instance, 0) == RKAU_OK);
    range.update();
    const std::vector<float> played = range.render(6000 - 4321);
    // The ending, after the crossfade and the ramp of the resume.
    const std::vector<float> rest(played.begin() + 1024, played.end());
    const std::vector<float> wanted(whole.begin() + (std::ptrdiff_t{4321 + 512} * 2), whole.end());
    CHECK(max_difference(rest, wanted) < range_tolerance);
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
}

} // namespace

TEST_CASE("loop ending: a sound in memory plays its last pass, then its ending, and ends") {
    for (const std::string_view mode : {"decoded", "compressed"}) {
        const PlayedLoop pcm{.start = 1000, .end = 3000};
        check_ending(RangeContext("ramp.wav", ramp_wav(4800), loop_settings(mode, pcm)), pcm, 4800);
        // The points are inside blocks of 1017 frames.
        const PlayedLoop adpcm{.start = 1500, .end = 4321};
        check_ending(RangeContext("line.wav", golden_bytes("input_adpcm_loop_stereo.wav"),
                                  loop_settings(mode, adpcm)),
                     adpcm, 6000);
        ByteDecoder decoder;
        decoder.unit = 64;
        decoder.priming = 100;
        const PlayedLoop plugin{.start = 2001, .end = 7777};
        check_ending(RangeContext(
                         "sound.tst", byte_file(9700), loop_settings(mode, plugin),
                         [](rkau_context_desc&) {},
                         [&decoder](rkau_context* context) { decoder.add_to(context); }),
                     plugin, 9600);
    }
}

TEST_CASE("loop ending: a loop up to the end of its sound ends after its last pass") {
    const std::string adpcm = golden_bytes("input_adpcm_loop_stereo.wav");
    for (const std::string_view mode : {"decoded", "compressed"}) {
        const std::string load = "loop = true\nload = '" + std::string(mode) + "'";
        check_ending(RangeContext("ramp.wav", ramp_wav(4800), load), {.start = 0, .end = 4800},
                     4800);
        check_ending(RangeContext("line.wav", adpcm, load + "\nloop_start = 1500"),
                     {.start = 1500, .end = 6000}, 6000);
        ByteDecoder decoder;
        check_ending(RangeContext(
                         "sound.tst", byte_file(9600), load, [](rkau_context_desc&) {},
                         [&decoder](rkau_context* context) { decoder.add_to(context); }),
                     {.start = 0, .end = 9600}, 9600);
    }
}

TEST_CASE("loop ending: a decoded loop of a few frames ends in its pass") {
    for (const PlayedLoop& loop :
         {PlayedLoop{.start = 100, .end = 101}, PlayedLoop{.start = 100, .end = 103}}) {
        check_ending(RangeContext("ramp.wav", ramp_wav(480), loop_settings("decoded", loop)), loop,
                     480);
    }
}

TEST_CASE("loop ending: an Ogg Vorbis file in memory plays its ending") {
    const PlayedLoop& loop = vorbis_loop;
    if (!has_vorbis()) {
        return;
    }
    const std::string bytes = golden_bytes("input_vorbis_intro_loop.ogg");
    check_ending(RangeContext("music.ogg", bytes, "loop = true\nload = 'compressed'"), loop,
                 120000);
    check_crossing(RangeContext("music.ogg", bytes, now_settings("compressed", loop, "0.05")), loop,
                   120000, 2400);
}

TEST_CASE("loop ending: a virtual instance leaves its loop and ends at the same time") {
    for (const std::string_view mode : {"decoded", "compressed"}) {
        check_virtual_end(mode);
    }
}

TEST_CASE("loop ending: a paused instance leaves its loop after the resume") {
    for (const std::string_view mode : {"decoded", "compressed"}) {
        check_paused_end(mode);
    }
}

TEST_CASE("loop ending: an instance that waits for its start plays its intro, loop and ending") {
    const PlayedLoop loop{.start = 1000, .end = 3000};
    const RangeContext range("ramp.wav", ramp_wav(4800), loop_settings("decoded", loop));
    REQUIRE(range.ok());
    const std::vector<float> whole = range.whole(4800);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(range.context, range.event(), &instance) == RKAU_OK);
    // Before the update that starts it.
    CHECK(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
    range.update();
    CHECK(max_difference(range.render(5000), played_to_end(whole, loop, 0, 5000)) <
          range_tolerance);
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
}

TEST_CASE("loop ending: a second call and a sound with no loop change nothing") {
    const RangeContext once("ramp.wav", ramp_wav(4800), "load = 'decoded'");
    REQUIRE(once.ok());
    const std::vector<float> whole = once.whole(4800);
    rkau_instance instance = once.play_at(0.0);
    std::vector<float> played = once.render(1024);
    CHECK(rkau_instance_end_loop(once.context, instance) == RKAU_OK);
    once.update();
    std::vector<float> rest = once.render(3976);
    played.insert(played.end(), rest.begin(), rest.end());
    CHECK(max_difference(played, played_to_end(whole, {}, 0, 5000)) < range_tolerance);

    const PlayedLoop loop{.start = 1000, .end = 3000};
    const RangeContext range("ramp.wav", ramp_wav(4800), loop_settings("decoded", loop));
    REQUIRE(range.ok());
    instance = range.play_at(0.0);
    played = range.render(2048);
    CHECK(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
    range.update();
    rest = range.render(1536);
    played.insert(played.end(), rest.begin(), rest.end());
    // In the ending.
    CHECK(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
    range.update();
    rest = range.render(2048);
    played.insert(played.end(), rest.begin(), rest.end());
    CHECK(max_difference(played, played_to_end(whole, loop, 2048, 5632)) < range_tolerance);
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
    // It ended.
    CHECK(rkau_instance_end_loop(range.context, instance) == RKAU_ERROR_STALE_HANDLE);
    CHECK(rkau_instance_end_loop(range.context, 0) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_instance_end_loop(nullptr, instance) == RKAU_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("loop ending: a stop fades the ending out, and counts for the limit until then") {
    const RangeContext range("ramp.wav", ramp_wav(9600),
                             loop_settings("decoded", {.start = 1000, .end = 3000}) +
                                 "\nmax_instances = 1");
    REQUIRE(range.ok());
    const rkau_instance instance = range.play_at(0.0);
    REQUIRE(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
    range.update();
    static_cast<void>(range.render(4096));
    CHECK(range.position(instance) == 4096.0 / rate);
    rkau_instance second = 0;
    CHECK(rkau_event_play(range.context, range.event(), &second) == RKAU_ERROR_INSTANCE_LIMIT);
    REQUIRE(rkau_instance_stop(range.context, instance, 0.01F) == RKAU_OK);
    range.update();
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_STOPPING);
    static_cast<void>(range.render(512));
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
}

TEST_CASE("loop ending: a sound in memory crosses over to its ending at once") {
    for (const std::string_view mode : {"decoded", "compressed"}) {
        const PlayedLoop pcm{.start = 1000, .end = 3000};
        check_crossing(RangeContext("ramp.wav", ramp_wav(4800), now_settings(mode, pcm, "0.01")),
                       pcm, 4800, 480);
        const PlayedLoop adpcm{.start = 1500, .end = 4321};
        check_crossing(RangeContext("line.wav", golden_bytes("input_adpcm_loop_stereo.wav"),
                                    now_settings(mode, adpcm, "0.02")),
                       adpcm, 6000, 960);
        ByteDecoder decoder;
        decoder.unit = 64;
        decoder.priming = 100;
        const PlayedLoop plugin{.start = 2001, .end = 7777};
        check_crossing(RangeContext(
                           "sound.tst", byte_file(9700), now_settings(mode, plugin, "0.01"),
                           [](rkau_context_desc&) {},
                           [&decoder](rkau_context* context) { decoder.add_to(context); }),
                       plugin, 9600, 480);
    }
}

TEST_CASE("loop ending: a crossfade of no frames goes to the ending at once") {
    const PlayedLoop loop{.start = 1500, .end = 4321};
    for (const std::string_view mode : {"decoded", "compressed"}) {
        check_crossing(RangeContext("line.wav", golden_bytes("input_adpcm_loop_stereo.wav"),
                                    now_settings(mode, loop, "0")),
                       loop, 6000, 0);
    }
}

TEST_CASE("loop ending: a crossfade longer than the ending ends with the ending") {
    // 300 frames of ending, and a crossfade of 480.
    const PlayedLoop loop{.start = 1000, .end = 18900};
    for (const std::string_view mode : {"decoded", "compressed", "stream"}) {
        check_crossing(RangeContext("line.wav", adpcm_wav(19200), now_settings(mode, loop, "0.01")),
                       loop, 19200, 300);
    }
}

TEST_CASE("loop ending: a loop with no ending fades out at once") {
    for (const std::string_view mode : {"decoded", "compressed", "stream"}) {
        const RangeContext range("ramp.wav", ramp_wav(48000),
                                 "loop = true\nloop_exit = 'now'\nloop_exit_fade = 0.01\nload = '" +
                                     std::string(mode) + "'");
        REQUIRE(range.ok());
        const std::vector<float> whole = range.whole(48000);
        const rkau_instance instance = range.play_at(0.0);
        static_cast<void>(range.render(20000));
        REQUIRE(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
        range.update();
        CHECK(range.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
        const std::vector<float> played = range.render(512);
        std::vector<float> wanted(1024);
        for (std::size_t frame = 0; frame < 480; ++frame) {
            const float gain = static_cast<float>(479 - frame) / 480.0F;
            wanted[frame * 2] = whole[(20000 + frame) * 2] * gain;
            wanted[(frame * 2) + 1] = whole[((20000 + frame) * 2) + 1] * gain;
        }
        CHECK(max_difference(played, wanted) < range_tolerance);
        CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
    }
}

TEST_CASE("loop ending: a virtual instance goes to its ending at once") {
    for (const std::string_view mode : {"decoded", "compressed"}) {
        for (const bool has_ending : {true, false}) {
            check_virtual_exit(mode, has_ending);
        }
    }
}

TEST_CASE("loop ending: a pitched sound ends the same in each memory mode") {
    const auto play = [](std::string_view mode, std::string_view exit, std::size_t ended) {
        const RangeContext range("line.wav", adpcm_wav(48000),
                                 loop_settings(mode, {.start = 12000, .end = 30001}) +
                                     "\npitch_semitones = 7\nloop_exit = '" + std::string(exit) +
                                     "'");
        CHECK(range.ok());
        const rkau_instance instance = range.play_at(0.0);
        std::vector<float> played = range.render(ended);
        CHECK(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
        range.update();
        const std::vector<float> rest = range.render(48000);
        played.insert(played.end(), rest.begin(), rest.end());
        CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
        return played;
    };
    // The loop end is near output frame 20023.
    for (const std::string_view exit : {"pass_end", "now"}) {
        for (const std::size_t ended : {5000U, 20018U, 20020U, 20021U, 20022U, 20024U, 33000U}) {
            CHECK(max_difference(play("compressed", exit, ended), play("decoded", exit, ended)) <
                  range_tolerance);
        }
    }
}

TEST_CASE("loop ending: a WAV stream ends its loop as a sound in memory") {
    check_stream("ramp.wav", ramp_wav(48000), {.start = 6000, .end = 30000}, 48000);
    check_stream("ramp.wav", ramp_wav(48000), {.start = 0, .end = 12001}, 48000);
    check_stream("line.wav", adpcm_wav(48000), {.start = 12000, .end = 30001}, 48000);
    // The whole ending is in memory.
    check_stream("ramp.wav", ramp_wav(48000), {.start = 6000, .end = 47500}, 48000);
}

TEST_CASE("loop ending: a Vorbis stream ends its loop as a sound in memory") {
    if (!has_vorbis()) {
        return;
    }
    check_stream("music.ogg", golden_bytes("input_vorbis_intro_loop.ogg"), vorbis_loop, 120000);
}

TEST_CASE("loop ending: a stream of a decoder plug-in ends its loop as a sound in memory") {
    for (const bool hides_frame_count : {false, true}) {
        ByteDecoder decoder;
        decoder.unit = 64;
        decoder.priming = 100;
        // The decoded file needs the frame count.
        check_stream(
            "sound.tst", byte_file(48100), {.start = 2001, .end = 27777}, 48000,
            [&decoder](rkau_context* context) {
                decoder.hides_frame_count = false;
                decoder.add_to(context);
            },
            [&] { decoder.hides_frame_count = hides_frame_count; });
    }
}

TEST_CASE("loop ending: a stream up to the end of its sound ends after its last pass") {
    const std::string load = "loop = true\nload = 'stream'";
    check_ending(RangeContext("ramp.wav", ramp_wav(24000), load), {.start = 0, .end = 24000},
                 24000);
    check_ending(RangeContext("line.wav", adpcm_wav(24000), load + "\nloop_start = 6000"),
                 {.start = 6000, .end = 24000}, 24000);
    for (const bool hides_frame_count : {false, true}) {
        ByteDecoder decoder;
        const RangeContext range(
            "sound.tst", byte_file(24000), load, [](rkau_context_desc&) {},
            [&decoder](rkau_context* context) { decoder.add_to(context); });
        decoder.hides_frame_count = hides_frame_count;
        check_ending(range, {.start = 0, .end = 24000}, 24000);
    }
    if (has_vorbis()) {
        check_ending(RangeContext("music.ogg", golden_bytes("input_vorbis_loop_stereo.ogg"), load),
                     {.start = 0, .end = 12000}, 12000);
    }
}

TEST_CASE("loop ending: the plays of a stream share the start of its ending") {
    const PlayedLoop loop{.start = 6000, .end = 30000};
    const RangeContext range("ramp.wav", ramp_wav(96000), loop_settings("stream", loop));
    REQUIRE(range.ok());
    const auto reads_of_play = [&range] {
        const std::size_t before = range.host.streams.total_reads();
        const rkau_instance instance = range.play_at(0.0);
        CHECK(range.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
        return range.host.streams.total_reads() - before;
    };
    const std::size_t first = reads_of_play();
    const std::size_t second = reads_of_play();
    CHECK(second < first);
    CHECK(reads_of_play() == second);
}

TEST_CASE("loop ending: a stream plays the start of its ending while the host is slow") {
    const PlayedLoop loop{.start = 6000, .end = 30000};
    RangeContext range("ramp.wav", ramp_wav(96000), now_settings("stream", loop, "0"));
    REQUIRE(range.ok());
    const std::vector<float> whole = range.whole(96000);
    const rkau_instance instance = range.play_at(0.0);
    static_cast<void>(range.render(8000));
    range.host.streams.set_mode(MemoryStreams::Mode::deferred);
    REQUIRE(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
    // The host completes no read. The default ring has 5 blocks of 32 KiB.
    constexpr std::size_t kept = std::size_t{5} * 32768 / sizeof(float) / 2;
    std::vector<float> played(kept * 2);
    for (std::size_t frame = 0; frame < kept; frame += 256) {
        rkau_context_update(range.context, 0.0F);
        rkau_context_render(range.context, played.data() + (frame * 2), 256);
    }
    const auto ending = whole.begin() + (std::ptrdiff_t{30000} * 2);
    // The last block needs 2 frames that the ring did not get.
    CHECK(max_difference({played.begin(), played.end() - 512},
                         {ending, ending + (kept * 2) - 512}) < range_tolerance);
    // It waits, and then it goes on to the end.
    static_cast<void>(range.render(96000 - 30000));
    range.settle();
    static_cast<void>(range.render(4096));
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
}

TEST_CASE("loop ending: a stop or a failed read while a stream reads its ending") {
    for (int updates = 0; updates < 16; ++updates) {
        for (const bool stops : {true, false}) {
            check_other_end(updates, stops);
        }
    }
}

TEST_CASE("loop ending: a stream file that changed has another ending") {
    const PlayedLoop loop{.start = 6000, .end = 30000};
    const RangeContext range("line.wav", ramp_wav(48000), loop_settings("stream", loop));
    check_ending(range, loop, 48000);
    const rkau_instance old = range.play_at(0.0);
    const std::string bytes = adpcm_wav(48000);
    range.host.files.add("line.wav", bytes);
    range.host.streams.add("line.wav", bytes);
    REQUIRE(rkau_file_changed(range.context, "line.wav", 8) == RKAU_OK);
    range.update();
    CHECK(range.state(old) == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(rkau_instance_stop(range.context, old, 0.0F) == RKAU_OK);
    check_ending(range, loop, 48000);
}

TEST_CASE("loop ending: a reload of the event file gives the endings of old loop points back") {
    const auto file = [](std::size_t end) {
        return "[events.sound]\nsounds = ['ramp.wav']\n" +
               loop_settings("stream", {.start = 6000, .end = end});
    };
    const RangeContext range("ramp.wav", ramp_wav(48000),
                             loop_settings("stream", {.start = 6000, .end = 30000}));
    REQUIRE(range.ok());
    std::size_t blocks = 0;
    for (std::size_t end = 30001; end < 30009; ++end) {
        const rkau_instance instance = range.play_at(0.0);
        range.host.files.add("events.toml", file(end));
        REQUIRE(rkau_file_changed(range.context, "events.toml", 11) == RKAU_OK);
        range.update();
        CHECK(rkau_instance_stop(range.context, instance, 0.0F) == RKAU_OK);
        range.update();
        static_cast<void>(range.render(512));
        const std::size_t now = range.host.allocator.live_allocations();
        CHECK((blocks == 0 || now == blocks));
        blocks = now;
    }
}

TEST_CASE("loop ending: a WAV file has no gap and no click at the end of its loop") {
    const std::string bytes = golden_bytes("input_intro_loop_stereo.wav");
    // The second pass ends after 57000 frames.
    check_golden("music.wav", bytes, "pass_end", 40000, 57000 - 2400, "event_loop_ending.wav",
                 range_tolerance);
    check_golden("music.wav", bytes, "now", 40000, 40000 - 2400, "event_loop_ending_now.wav",
                 range_tolerance);
}

TEST_CASE("loop ending: an Ogg Vorbis file has no gap and no click at the end of its loop") {
    if (!has_vorbis()) {
        return;
    }
    const std::string bytes = golden_bytes("input_vorbis_intro_loop.ogg");
    // Two decoders, so a small difference. The second pass ends after 168000
    // frames.
    check_golden("music.ogg", bytes, "pass_end", 100000, 168000 - 2400,
                 "event_vorbis_loop_ending.wav", 2e-5F);
    check_golden("music.ogg", bytes, "now", 100000, 100000 - 2400,
                 "event_vorbis_loop_ending_now.wav", 2e-5F);
}

TEST_CASE("loop ending: an instance that fades out after a stop stays in its loop") {
    const PlayedLoop loop{.start = 1000, .end = 3000};
    for (const bool updates : {false, true}) {
        const RangeContext range("ramp.wav", ramp_wav(9600), now_settings("decoded", loop, "0.01"));
        REQUIRE(range.ok());
        const std::vector<float> whole = range.whole(9600);
        const rkau_instance instance = range.play_at(0.0);
        static_cast<void>(range.render(1536));
        REQUIRE(rkau_instance_stop(range.context, instance, 0.02F) == RKAU_OK);
        if (updates) {
            range.update();
        }
        CHECK(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
        range.update();
        std::vector<float> wanted = played_part(whole, 1536, 960, loop);
        for (std::size_t sample = 0; sample < wanted.size(); ++sample) {
            // With the fade in of played_part() for a start in the middle.
            const std::size_t frame = sample / 2;
            const float fade_in = std::min(static_cast<float>(frame + 1) / 240.0F, 1.0F);
            wanted[sample] *= static_cast<float>(959 - frame) / 960.0F / fade_in;
        }
        CHECK(max_difference(range.render(960), wanted) < 1e-5F);
        static_cast<void>(range.render(1));
        CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
    }
}

TEST_CASE("loop ending: a paused instance crosses over to its ending after the resume") {
    for (const std::string_view mode : {"decoded", "compressed"}) {
        check_paused_exit(mode);
    }
}

TEST_CASE("loop ending: a stop in the same update keeps its own fade") {
    const RangeContext range("ramp.wav", ramp_wav(9600),
                             "load = 'decoded'\nloop = true\nloop_exit = 'now'");
    REQUIRE(range.ok());
    const rkau_instance instance = range.play_at(0.0);
    static_cast<void>(range.render(1024));
    CHECK(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
    CHECK(rkau_instance_stop(range.context, instance, 0.02F) == RKAU_OK);
    range.update();
    // The fade of the end of the loop has 480 frames, and that of the stop 960.
    static_cast<void>(range.render(959));
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_STOPPING);
    static_cast<void>(range.render(1));
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
}

TEST_CASE("loop ending: an end at once does nothing with no loop, and again in the ending") {
    // The event file gives a warning for the key with no loop.
    const RangeContext once("ramp.wav", ramp_wav(4800), "load = 'decoded'\nloop_exit = 'now'");
    REQUIRE(once.ok());
    const std::vector<float> whole = once.whole(4800);
    CHECK(max_difference(play_and_end(once, 1024, 4864), played_to_end(whole, {}, 0, 4864)) <
          range_tolerance);

    const PlayedLoop loop{.start = 1000, .end = 15000};
    for (const std::string_view mode : {"decoded", "compressed", "stream"}) {
        const RangeContext range("ramp.wav", ramp_wav(18000), now_settings(mode, loop, "0"));
        REQUIRE(range.ok());
        const std::vector<float> sound = range.whole(18000);
        const rkau_instance instance = range.play_at(0.0);
        static_cast<void>(range.render(1024));
        for (const std::ptrdiff_t from : {15000, 15512}) {
            CHECK(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
            range.update();
            const std::vector<float> wanted(sound.begin() + (from * 2),
                                            sound.begin() + ((from + 512) * 2));
            CHECK(max_difference(range.render(512), wanted) < range_tolerance);
        }
    }
}

TEST_CASE("loop ending: a stream of an unknown length tells its position in the ending") {
    const std::string settings = loop_settings("stream", vorbis_loop) + "\nloop_exit = '";
    for (const std::string_view exit : {"pass_end", "now"}) {
        if (!has_vorbis()) {
            return;
        }
        const RangeContext range("music.ogg", golden_bytes("input_vorbis_intro_loop.ogg"),
                                 settings + std::string(exit) + "'");
        REQUIRE(range.ok());
        const rkau_instance instance = range.play_at(0.0);
        // In the second pass.
        static_cast<void>(range.render(100000));
        REQUIRE(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
        range.update();
        const std::size_t to_ending = exit == "now" ? 0 : 168000 - 100000;
        static_cast<void>(range.render(to_ending + 1000));
        CHECK(range.position(instance) == 97000.0 / rate);
        static_cast<void>(range.render(22999));
        CHECK(range.position(instance) == 119999.0 / rate);
        // The last frame and one more, with no update after them.
        std::vector<float> rest(4);
        CHECK(rkau_context_render(range.context, rest.data(), 2) == RKAU_OK);
        CHECK(range.position(instance) == 120000.0 / rate);
    }
}

TEST_CASE("loop ending: a stream whose loop ends with the file fades out at once") {
    if (!has_vorbis()) {
        return;
    }
    // The library does not know the length of the stream, so it cannot tell a
    // loop up to the end of the file from one with an ending.
    const PlayedLoop loop{.start = 24000, .end = 120000};
    const std::string bytes = golden_bytes("input_vorbis_intro_loop.ogg");
    const RangeContext stream("music.ogg", bytes, now_settings("stream", loop, "0.01"));
    const RangeContext decoded("music.ogg", bytes, now_settings("decoded", loop, "0.01"));
    REQUIRE(stream.ok());
    REQUIRE(decoded.ok());
    for (const std::size_t ended : {10000U, 60000U, 119900U, 150000U}) {
        CHECK(max_difference(play_and_end(stream, ended, ended + 512),
                             play_and_end(decoded, ended, ended + 512)) < range_tolerance);
    }
}

TEST_CASE("loop ending: a stream at 96 kHz has the whole crossfade, up to a limit") {
    constexpr std::size_t file_frames = 240000;
    const PlayedLoop loop{.start = 6000, .end = 110000};
    std::vector<double> samples(file_frames * 2);
    for (std::size_t frame = 0; frame < file_frames; ++frame) {
        samples[frame * 2] = static_cast<double>(frame % 1000) / 1000.0;
        samples[(frame * 2) + 1] = -static_cast<double>(frame % 700) / 700.0;
    }
    const std::string bytes = rakit::test::make_wav(
        {.encoding = rakit::test::WavEncoding::pcm16, .channel_count = 2, .sample_rate = 96000},
        samples);
    const auto check = [&](std::string_view fade, std::size_t cross_frames) {
        const RangeContext range(
            "fast.wav", bytes, now_settings("stream", loop, fade),
            [](rkau_context_desc& desc) { desc.sample_rate = 96000; }, no_change);
        const std::vector<float> whole = range.whole(file_frames);
        constexpr std::size_t frames = 8192 + 131072;
        CHECK(max_difference(play_and_end(range, 8192, frames),
                             crossed_to_end(whole, loop, 8192, cross_frames, frames)) <
              range_tolerance);
    };
    check("0.01", 960);
    check("0.1", 9600);
    // The kept frames are for 1 second at 48 kHz and a ring of 20480 frames of
    // floats, and the last half of the ring stays for the next reads.
    check("1", 48000 + 10240);
}

TEST_CASE("loop ending: an ending of 2 frames ends on time at a pitch") {
    for (const std::string_view mode : {"decoded", "compressed"}) {
        const RangeContext range("line.wav", mode == "decoded" ? ramp_wav(4802) : adpcm_wav(4802),
                                 now_settings(mode, {.start = 1000, .end = 4800}, "0") +
                                     "\npitch_semitones = 12");
        REQUIRE(range.ok());
        const rkau_instance instance = range.play_at(0.0);
        static_cast<void>(range.render(512));
        REQUIRE(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
        range.update();
        // One frame plays 2 frames of the file.
        static_cast<void>(range.render(1));
        CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
    }
}

TEST_CASE("loop ending: a loop with no ending and no fade stops at once") {
    for (const std::string_view mode : {"decoded", "compressed", "stream"}) {
        const RangeContext range("ramp.wav", ramp_wav(48000),
                                 "loop = true\nloop_exit = 'now'\nloop_exit_fade = 0\nload = '" +
                                     std::string(mode) + "'");
        REQUIRE(range.ok());
        const std::vector<float> played = play_and_end(range, 3072, 3584);
        const std::vector<float> rest(played.begin() + 6144, played.end());
        CHECK(max_difference(rest, std::vector<float>(1024)) == 0.0F);
    }
}

TEST_CASE("loop ending: the time of an exit at once does not change with the rates") {
    // At 24 kHz, each second frame of the output is a frame of the file.
    std::vector<double> samples(9600);
    for (std::size_t frame = 0; frame < samples.size(); ++frame) {
        samples[frame] = static_cast<double>(frame % 1000) / 1000.0;
    }
    const std::string bytes = rakit::test::make_wav(
        {.encoding = rakit::test::WavEncoding::float32, .channel_count = 1, .sample_rate = 24000},
        samples);
    const RangeContext range("slow.wav", bytes,
                             now_settings("decoded", {.start = 1000, .end = 6000}, "0.01"));
    const std::vector<float> played = play_and_end(range, 2048, 2048 + 7300);
    for (const std::size_t frame : {0U, 100U, 239U, 240U, 3599U}) {
        const float share = std::min(static_cast<float>(frame + 1) / 241.0F, 1.0F);
        const auto from = static_cast<float>(samples[1024 + frame]);
        const auto into = static_cast<float>(samples[6000 + frame]);
        CHECK(std::abs(played[(2048 + (frame * 2)) * 2] - (from + ((into - from) * share))) <
              1e-5F);
    }

    const RangeContext whole("slow.wav", bytes, "load = 'decoded'\nloop = true\nloop_exit = 'now'");
    REQUIRE(whole.ok());
    const rkau_instance instance = whole.play_at(0.0);
    static_cast<void>(whole.render(1024));
    REQUIRE(rkau_instance_end_loop(whole.context, instance) == RKAU_OK);
    whole.update();
    static_cast<void>(whole.render(479));
    CHECK(whole.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
    static_cast<void>(whole.render(1));
    CHECK(whole.state(instance) == RKAU_INSTANCE_STATE_ENDED);
}

TEST_CASE("loop ending: an instance in the place of one that left its loop still loops") {
    const PlayedLoop loop{.start = 1000, .end = 3000};
    const RangeContext range("ramp.wav", ramp_wav(4800), loop_settings("decoded", loop));
    REQUIRE(range.ok());
    const std::vector<float> whole = range.whole(4800);
    // It ends before the update that starts it.
    rkau_instance first = 0;
    REQUIRE(rkau_event_play(range.context, range.event(), &first) == RKAU_OK);
    CHECK(rkau_instance_end_loop(range.context, first) == RKAU_OK);
    CHECK(rkau_instance_stop(range.context, first, 0.0F) == RKAU_OK);
    range.update();
    const rkau_instance second = range.play_at(0.0);
    CHECK(max_difference(range.render(9600), played_part(whole, 0, 9600, loop)) < range_tolerance);
    CHECK(range.state(second) == RKAU_INSTANCE_STATE_PLAYING);
}
