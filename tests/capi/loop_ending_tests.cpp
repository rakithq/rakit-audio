// Tests of the end of a loop and of the ending of a sound through the C API
// (docs/adr/0025-loop-ending.md).
#include "byte_decoder.hpp"
#include "golden_audio.hpp"
#include "golden_wav.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "range_context.hpp"

#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::byte_file;
using rakit::test::ByteDecoder;
using rakit::test::golden_bytes;
using rakit::test::loop_settings;
using rakit::test::max_difference;
using rakit::test::PlayedLoop;
using rakit::test::ramp_wav;
using rakit::test::range_tolerance;
using rakit::test::RangeContext;

namespace {

constexpr double rate = 48000.0;

// The frames of the file that a play from its start gives, when the game ends
// the loop after `ended` frames and the pass that plays then is the last one:
// the ending follows it, and then silence up to `frames` frames.
std::vector<float> played_to_end(const std::vector<float>& whole, const PlayedLoop& loop,
                                 std::size_t ended, std::size_t frames) {
    std::vector<float> samples;
    std::size_t frame = 0;
    for (std::size_t count = 0; count < frames; ++count) {
        const bool inside = (frame * 2) + 1 < whole.size();
        samples.push_back(inside ? whole[frame * 2] : 0.0F);
        samples.push_back(inside ? whole[(frame * 2) + 1] : 0.0F);
        ++frame;
        if (frame == loop.end && count + 1 <= ended) {
            frame = loop.start;
        }
    }
    return samples;
}

// Plays "sound" from its start and ends its loop after `ended` frames. Gives
// the frames of the whole play and some more, and checks that it ends.
std::vector<float> play_and_end(const RangeContext& range, std::size_t ended, std::size_t frames) {
    const rkau_instance instance = range.play_at(0.0);
    std::vector<float> played = range.render(ended);
    CHECK(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
    range.update();
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
    const std::vector<float> rest = range.render(frames - ended);
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
    played.insert(played.end(), rest.begin(), rest.end());
    return played;
}

// Ends the loop of "sound" at different places, also where the voice has read
// the start of the next pass, and compares each play with the decoded file.
void check_ending(const RangeContext& range, const PlayedLoop& loop, std::size_t file_frames) {
    REQUIRE(range.ok());
    const std::vector<float> whole = range.whole(file_frames);
    const std::size_t length = loop.end - loop.start;
    const std::vector<std::size_t> places{
        0,
        loop.start / 2,
        loop.start + (length / 2),
        loop.end - 4,
        loop.end - 3,
        loop.end - 2,
        loop.end - 1,
        loop.end,
        loop.end + 1,
        loop.end + (2 * length) - 2,
        loop.end + (2 * length) + 7,
    };
    for (const std::size_t ended : places) {
        const std::size_t frames = ended + length + file_frames;
        CHECK(max_difference(play_and_end(range, ended, frames),
                             played_to_end(whole, loop, ended, frames)) < range_tolerance);
    }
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
    const PlayedLoop loop{.start = 24000, .end = 96000};
    if ((rkau_get_build_options() & RKAU_BUILD_OPTION_VORBIS) == 0) {
        return;
    }
    check_ending(RangeContext("music.ogg", golden_bytes("input_vorbis_intro_loop.ogg"),
                              "loop = true\nload = 'compressed'"),
                 loop, 120000);
}

TEST_CASE("loop ending: a virtual instance leaves its loop and ends at the same time") {
    for (const std::string_view mode : {"decoded", "compressed"}) {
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
}

TEST_CASE("loop ending: a paused instance leaves its loop after the resume") {
    for (const std::string_view mode : {"decoded", "compressed"}) {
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
