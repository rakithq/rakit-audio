// Tests of the loop points of events and of sound files through the C API,
// for sounds in memory. The loops of streams are in stream_range_tests.cpp.
#include "byte_decoder.hpp"
#include "golden_audio.hpp"
#include "golden_wav.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "range_context.hpp"
#include "wav_chunks.hpp"

#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::byte_file;
using rakit::test::ByteDecoder;
using rakit::test::check_loop;
using rakit::test::check_pitched_loop;
using rakit::test::loop_chunk;
using rakit::test::loop_settings;
using rakit::test::max_difference;
using rakit::test::played_part;
using rakit::test::PlayedLoop;
using rakit::test::ramp_wav;
using rakit::test::RangeContext;
using rakit::test::with_chunks;

namespace {

constexpr double rate = 48000.0;
constexpr float tolerance = 1e-6F;

std::string warnings_of(const RangeContext& range) {
    return range.host.diagnostics.text();
}

} // namespace

TEST_CASE("loop points: a WAV file plays its intro once and then its loop in each memory mode") {
    for (const std::string_view mode : {"decoded", "compressed"}) {
        const PlayedLoop loop{.start = 1000, .end = 3000};
        check_loop(RangeContext("ramp.wav", ramp_wav(4800), loop_settings(mode, loop)), loop, 4800);
        // A loop up to the end of the file.
        const PlayedLoop to_end{.start = 1000, .end = 4800};
        check_loop(RangeContext("ramp.wav", ramp_wav(4800), loop_settings(mode, to_end)), to_end,
                   4800);
        // A loop from the start of the file.
        const PlayedLoop from_start{.start = 0, .end = 2999};
        check_loop(RangeContext("ramp.wav", ramp_wav(4800), loop_settings(mode, from_start)),
                   from_start, 4800);
    }
}

TEST_CASE("loop points: an IMA ADPCM file loops at the exact frames in each memory mode") {
    const std::string bytes = rakit::test::golden_bytes("input_adpcm_loop_stereo.wav");
    for (const std::string_view mode : {"decoded", "compressed"}) {
        for (const PlayedLoop& loop :
             {PlayedLoop{.start = 1500, .end = 4321}, PlayedLoop{.start = 2034, .end = 6000}}) {
            check_loop(RangeContext("line.wav", bytes, loop_settings(mode, loop)), loop, 6000);
        }
    }
}

TEST_CASE("loop points: a file of a decoder plug-in loops at the exact frames") {
    ByteDecoder decoder;
    decoder.unit = 64;
    decoder.priming = 100;
    for (const std::string_view mode : {"decoded", "compressed"}) {
        const PlayedLoop loop{.start = 2001, .end = 7777};
        check_loop(RangeContext(
                       "sound.tst", byte_file(9700), loop_settings(mode, loop),
                       [](rkau_context_desc&) {},
                       [&decoder](rkau_context* context) { decoder.add_to(context); }),
                   loop, 9600);
    }
}

TEST_CASE("loop points: one key alone goes to the start or the end of the file") {
    check_loop(RangeContext("ramp.wav", ramp_wav(4800), "loop = true\nloop_start = 1200"),
               {.start = 1200, .end = 4800}, 4800);
    check_loop(RangeContext("ramp.wav", ramp_wav(4800), "loop = true\nloop_end = 3500"),
               {.start = 0, .end = 3500}, 4800);
}

TEST_CASE("loop points: the resampler reads over the jump") {
    // An octave up: the play reads each second frame, on each pass from the
    // place where the last pass ended.
    RangeContext range("ramp.wav", ramp_wav(4800),
                       "load = 'decoded'\nloop = true\nloop_start = 1000\nloop_end = 3001\n"
                       "pitch_semitones = 12");
    RangeContext compressed("ramp.wav", ramp_wav(4800),
                            "loop = true\nloop_start = 1000\nloop_end = 3001\n"
                            "pitch_semitones = 12");
    REQUIRE(range.ok());
    REQUIRE(compressed.ok());
    const std::vector<float> whole = range.whole(4800);
    range.play_at(0.0);
    compressed.play_at(0.0);
    const std::vector<float> played = range.render(4000);
    CHECK(max_difference(played, compressed.render(4000)) < tolerance);
    std::size_t frame = 0;
    std::size_t wrong = 0;
    for (std::size_t index = 0; index < 4000; ++index) {
        wrong += std::abs(played[index * 2] - whole[frame * 2]) < tolerance ? 0U : 1U;
        frame += 2;
        frame = frame >= 3001 ? frame - 2001 : frame;
    }
    CHECK(wrong == 0);
}

TEST_CASE("loop points: the resampler reads over the jump in each kind of source") {
    check_pitched_loop("ramp.wav", ramp_wav(48000), [](rkau_context*) {});
    check_pitched_loop("line.wav", rakit::test::adpcm_wav(48000), [](rkau_context*) {});
    ByteDecoder decoder;
    decoder.unit = 64;
    check_pitched_loop("sound.tst", byte_file(48000),
                       [&decoder](rkau_context* context) { decoder.add_to(context); });
}

TEST_CASE("loop points: a changed event file or sound file applies from the next play") {
    RangeContext range("ramp.wav", ramp_wav(48000),
                       "load = 'compressed'\nloop = true\nloop_start = 12000\nloop_end = 30000");
    REQUIRE(range.ok());
    const std::vector<float> whole = range.whole(48000);
    const auto change = [&range](std::string_view path, const std::string& bytes) {
        range.host.files.add(std::string(path), bytes);
        CHECK(rkau_file_changed(range.context, path.data(), path.size()) == RKAU_OK);
    };
    const auto check_play = [&range, &whole](const PlayedLoop& loop) {
        const rkau_instance instance = range.play_at(0.0);
        CHECK(max_difference(range.render(60000), played_part(whole, 0, 60000, loop)) < tolerance);
        CHECK(rkau_instance_stop(range.context, instance, 0.0F) == RKAU_OK);
        range.settle();
        static_cast<void>(range.render(1));
    };
    const std::string events = "[events.whole]\nsounds = ['ramp.wav']\nload = 'decoded'\n"
                               "[events.sound]\nsounds = ['ramp.wav']\nloop = true\n";
    // The instance that plays keeps its loop.
    const rkau_instance old = range.play_at(0.0);
    static_cast<void>(range.render(1000));
    change("events.toml", events + "loop_start = 24000\n");
    std::vector<float> expected =
        played_part(whole, 0, 61000, PlayedLoop{.start = 12000, .end = 30000});
    expected.erase(expected.begin(), expected.begin() + 2000);
    CHECK(max_difference(range.render(60000), expected) < tolerance);
    CHECK(rkau_instance_stop(range.context, old, 0.0F) == RKAU_OK);
    range.settle();
    static_cast<void>(range.render(1));
    check_play({.start = 24000, .end = 48000});
    // The points of a changed sound file, and a warning when they are bad.
    change("events.toml", events);
    change("ramp.wav", with_chunks(ramp_wav(48000), loop_chunk({{.start = 6000, .last = 19999}})));
    check_play({.start = 6000, .end = 20000});
    CHECK(warnings_of(range).empty());
    change("ramp.wav", with_chunks(ramp_wav(48000), loop_chunk({{.start = 60000, .last = 70000}})));
    CHECK(warnings_of(range).contains("ramp.wav"));
    check_play({.start = 0, .end = 48000});
}

TEST_CASE("loop points: the smpl chunk of a WAV file gives the loop") {
    // The chunk has the last frame of a loop. The first loop is a ping-pong
    // loop, which the library does not play.
    const std::string bytes =
        with_chunks(ramp_wav(4800), loop_chunk({
                                        {.type = 1, .start = 5, .last = 500},
                                        {.type = 0, .start = 1000, .last = 2999},
                                        {.type = 0, .start = 0, .last = 4000},
                                    }));
    for (const std::string_view mode : {"decoded", "compressed"}) {
        const std::string load = "load = '" + std::string(mode) + "'\n";
        const RangeContext range("ramp.wav", bytes, load + "loop = true");
        check_loop(range, {.start = 1000, .end = 3000}, 4800);
        CHECK(warnings_of(range).empty());
        // The keys of the event win.
        check_loop(RangeContext("ramp.wav", bytes, load + "loop = true\nloop_start = 0"),
                   {.start = 0, .end = 4800}, 4800);
        // With no loop, the whole file plays once.
        const RangeContext once("ramp.wav", bytes, load);
        REQUIRE(once.ok());
        const std::vector<float> whole = once.whole(4800);
        const rkau_instance instance = once.play_at(0.0);
        CHECK(max_difference(once.render(5000), played_part(whole, 0, 5000)) < tolerance);
        CHECK(once.state(instance) == RKAU_INSTANCE_STATE_ENDED);
    }
}

TEST_CASE("loop points: a WAV file with an intro and a loop has no gap and no click at its jump") {
    const rakit::test::WavAudio golden = rakit::test::golden_audio("event_intro_loop.wav");
    const std::string bytes = rakit::test::golden_bytes("input_intro_loop_stereo.wav");
    for (const std::string_view mode : {"decoded", "compressed", "stream"}) {
        const RangeContext range("music.wav", bytes,
                                 "loop = true\nload = '" + std::string(mode) + "'");
        REQUIRE(range.ok());
        range.play_at(0.0);
        CHECK(max_difference(range.render(36000), golden.samples) < tolerance);
    }
}

TEST_CASE("loop points: bad points are a warning, and the whole file loops") {
    const RangeContext after("ramp.wav", ramp_wav(4800), "loop = true\nloop_start = 4800");
    check_loop(after, {.start = 0, .end = 4800}, 4800);
    CHECK(warnings_of(after) ==
          "warning events.toml:2:11 the sound file 'ramp.wav' has a loop start that is not before "
          "its loop end or its last frame; the whole sound loops\n");
    const RangeContext backward(
        "ramp.wav",
        with_chunks(ramp_wav(4800), loop_chunk({{.type = 0, .start = 3000, .last = 1000}})),
        "loop = true");
    check_loop(backward, {.start = 0, .end = 4800}, 4800);
    CHECK(warnings_of(backward) ==
          "warning events.toml:2:11 the sound file 'ramp.wav' has a loop start that is not before "
          "its loop end or its last frame; the whole sound loops\n");
    // A compressed sound that decodes while it plays needs 10 ms.
    const RangeContext small("line.wav", rakit::test::golden_bytes("input_adpcm_loop_stereo.wav"),
                             "loop = true\nloop_start = 100\nloop_end = 579");
    check_loop(small, {.start = 0, .end = 6000}, 6000);
    CHECK(warnings_of(small) ==
          "warning events.toml:2:11 the sound file 'line.wav' has a loop that is too short for a "
          "sound that decodes while it plays; the whole sound loops (the load mode 'decoded' "
          "takes each loop)\n");
}

TEST_CASE("loop points: a loop end after the file is a warning, and the loop ends at its end") {
    const RangeContext range("ramp.wav", ramp_wav(4800),
                             "loop = true\nloop_start = 1000\nloop_end = 4801");
    check_loop(range, {.start = 1000, .end = 4800}, 4800);
    CHECK(warnings_of(range) ==
          "warning events.toml:2:11 the sound file 'ramp.wav' has a loop end after its last frame; "
          "the loop ends at the last frame\n");
}

TEST_CASE("loop points: a file with no frames ends, with loop points and a start position") {
    for (const std::string_view mode : {"decoded", "compressed", "stream"}) {
        const RangeContext range("ramp.wav", ramp_wav(0),
                                 loop_settings(mode, {.start = 1000, .end = 20000}));
        REQUIRE(range.ok());
        for (const double seconds : {0.0, 0.1}) {
            const rkau_instance instance = range.play_at(seconds);
            CHECK(max_difference(range.render(512), std::vector<float>(1024)) == 0.0F);
            CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
        }
    }
}

TEST_CASE("loop points: bad points of a file do not matter in an event with no loop") {
    const RangeContext range(
        "ramp.wav",
        with_chunks(ramp_wav(4800), loop_chunk({{.type = 0, .start = 3000, .last = 1000}})), "");
    REQUIRE(range.ok());
    CHECK(warnings_of(range).empty());
}

TEST_CASE("loop points: a decoded sound can loop a few frames") {
    const PlayedLoop loop{.start = 100, .end = 101};
    check_loop(RangeContext("ramp.wav", ramp_wav(480), loop_settings("decoded", loop)), loop, 480);
    const PlayedLoop three{.start = 100, .end = 103};
    check_loop(RangeContext("ramp.wav", ramp_wav(480), loop_settings("decoded", three)), three,
               480);
}

TEST_CASE("loop points: the play position goes back to the loop start") {
    RangeContext range("ramp.wav", ramp_wav(4800),
                       "loop = true\nloop_start = 1000\nloop_end = 3000");
    REQUIRE(range.ok());
    const rkau_instance instance = range.play_at(0.0);
    static_cast<void>(range.render(2560));
    CHECK(range.position(instance) == 2560.0 / rate);
    static_cast<void>(range.render(512));
    CHECK(range.position(instance) == 1072.0 / rate);
}

TEST_CASE("loop points: a virtual instance goes on in its loop") {
    RangeContext range("line.wav", rakit::test::golden_bytes("input_adpcm_loop_stereo.wav"),
                       "loop = true\nloop_start = 1500\nloop_end = 4321");
    REQUIRE(range.ok());
    rkau_bus_id master = 0;
    REQUIRE(rkau_bus_find(range.context, "master", 6, &master) == RKAU_OK);
    const rkau_instance instance = range.play_at(0.0);
    static_cast<void>(range.render(512));
    REQUIRE(rkau_bus_set_volume(range.context, master, 0.0F) == RKAU_OK);
    range.settle();
    static_cast<void>(range.render(8192));
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_VIRTUAL);
    const double before = range.position(instance);
    CHECK(before == static_cast<double>(1500 + ((8704 - 1500) % 2821)) / rate);
    REQUIRE(rkau_bus_set_volume(range.context, master, 1.0F) == RKAU_OK);
    range.settle();
    static_cast<void>(range.render(4096));
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
    // It sounds again as the loop at its position.
    const auto first = static_cast<std::size_t>(std::llround(range.position(instance) * rate));
    const std::vector<float> played = range.render(5000);
    REQUIRE(rkau_instance_stop(range.context, instance, 0.0F) == RKAU_OK);
    range.settle();
    static_cast<void>(range.render(256));
    const std::vector<float> whole = range.whole(6000);
    std::vector<float> wanted;
    std::size_t frame = first;
    for (std::size_t count = 0; count < 5000; ++count) {
        wanted.push_back(whole[frame * 2]);
        wanted.push_back(whole[(frame * 2) + 1]);
        ++frame;
        frame = frame == 4321 ? 1500 : frame;
    }
    CHECK(max_difference(played, wanted) < tolerance);
}
