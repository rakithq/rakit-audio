// Tests of the snapshots of a mix through the C API.
#include "global_new_counter.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "tone_measure.hpp"
#include "wav_bytes.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::amplitude_of;
using rakit::test::butterworth_gain;
using rakit::test::count_differences;
using rakit::test::decibels;
using rakit::test::FilterShape;
using rakit::test::largest_step;
using rakit::test::make_wav;
using rakit::test::mix_sample_rate;
using rakit::test::MixContext;
using rakit::test::WavEncoding;
using rakit::test::WavSpec;

namespace {

// The frames of one game frame of 10 ms.
constexpr std::size_t game_frame = 480;

// Loads `mix` and the events of these tests: "one" plays 1 in each frame on
// the bus sfx for 10 s, so that the output is the gain of the bus, and
// "music" the same on the bus music; "tone" (1 kHz) and "high" (4 kHz) loop a
// sine of 0.5 on the bus sfx; "line" plays 5 s of silence on the bus dialog.
void load(MixContext& context, std::string_view mix) {
    const WavSpec format{.encoding = WavEncoding::float32};
    context.host.files.add("one.wav", make_wav(format, std::vector<double>(480000, 1.0)));
    context.host.files.add("line.wav", make_wav(format, std::vector<double>(240000, 0.0)));
    REQUIRE(context.load_mix(mix) == RKAU_OK);
    REQUIRE(context.load_events("[events.one]\nsounds = ['one.wav']\nbus = 'sfx'\n"
                                "[events.music]\nsounds = ['one.wav']\nbus = 'music'\n"
                                "[events.tone]\nsounds = ['tone.wav']\nloop = true\nbus = 'sfx'\n"
                                "[events.high]\nsounds = ['high.wav']\nloop = true\nbus = 'sfx'\n"
                                "[events.line]\nsounds = ['line.wav']\nbus = 'dialog'\n") ==
            RKAU_OK);
    CHECK(context.host.diagnostics.text().empty());
}

constexpr std::string_view buses = "[bus.sfx]\n[bus.music]\n[bus.dialog]\n";

rkau_snapshot_id find(const MixContext& context, std::string_view name) {
    rkau_snapshot_id snapshot = 0;
    CHECK(rkau_snapshot_find(context.get(), name.data(), name.size(), &snapshot) == RKAU_OK);
    return snapshot;
}

void set_active(const MixContext& context, std::string_view name, std::uint32_t active) {
    REQUIRE(rkau_snapshot_set_active(context.get(), find(context, name), active) == RKAU_OK);
}

// The last frame of each of `count` game frames: an update, then 10 ms of
// output.
std::vector<double> gains_after(const MixContext& context, std::size_t count) {
    std::vector<double> gains;
    for (std::size_t step = 0; step < count; ++step) {
        context.update(0.01F);
        gains.push_back(static_cast<double>(context.render_left(game_frame).back()));
    }
    return gains;
}

// The gain in dB of a tone of 0.5 in each of `count` game frames.
std::vector<double> tone_levels(const MixContext& context, double frequency, std::size_t count) {
    std::vector<double> levels;
    for (std::size_t step = 0; step < count; ++step) {
        context.update(0.01F);
        const std::vector<float> samples = context.render_left(game_frame);
        levels.push_back(decibels(amplitude_of(samples, frequency, 0, mix_sample_rate) / 0.5));
    }
    return levels;
}

// The number of values that are not near `expected(number)`, where the first
// value has the number 1: the game frames since the change.
template <class Expected>
std::size_t count_wrong(const std::vector<double>& values, const Expected& expected,
                        double tolerance = 1e-5) {
    std::size_t wrong = 0;
    for (std::size_t index = 0; index < values.size(); ++index) {
        if (std::abs(values[index] - expected(static_cast<double>(index + 1))) > tolerance) {
            ++wrong;
        }
    }
    return wrong;
}

// The linear gain of `level` in dB.
double gain(double level) {
    return std::pow(10.0, level / 20.0);
}

} // namespace

TEST_CASE("snapshot fades the volume of a bus in a straight line as a gain, and back") {
    MixContext context;
    load(context, "[bus.sfx]\nvolume_db = -6\n[bus.music]\n[bus.dialog]\n"
                  "[snapshot.pause]\nfade_ms = 200\n[snapshot.pause.bus.sfx]\nvolume_db = -20\n");
    REQUIRE(context.play("one") != 0);
    const double base = gain(-6.0);
    CHECK(count_wrong(gains_after(context, 3), [&](double) { return base; }) == 0);
    set_active(context, "pause", 1);
    // 20 game frames from -6 dB to -20 dB: not -26 dB, a snapshot sets a
    // value.
    CHECK(count_wrong(gains_after(context, 30), [&](double frame) {
              return std::lerp(base, 0.1, std::min(frame / 20.0, 1.0));
          }) == 0);
    set_active(context, "pause", 0);
    CHECK(count_wrong(gains_after(context, 30), [&](double frame) {
              return std::lerp(0.1, base, std::min(frame / 20.0, 1.0));
          }) == 0);
}

TEST_CASE("snapshot output is exactly the one of the mix file after the fade back") {
    constexpr std::string_view mix = "[bus.sfx]\nvolume_db = -3.7\n[bus.music]\n[bus.dialog]\n"
                                     "[bus.master]\nvolume_db = 1.3\n"
                                     "[snapshot.pause]\nfade_ms = 50\n"
                                     "[snapshot.pause.bus.sfx]\nvolume_db = -20\n"
                                     "low_pass_hz = 500\nhigh_pass_hz = 200\n"
                                     "[snapshot.pause.bus.master]\nvolume_db = -9\n";
    MixContext changed;
    MixContext fixed;
    load(changed, mix);
    load(fixed, mix);
    REQUIRE(changed.play("tone") != 0);
    REQUIRE(fixed.play("tone") != 0);
    const auto step = [](const MixContext& context, int count) {
        std::vector<float> last;
        for (int index = 0; index < count; ++index) {
            context.update(0.01F);
            last = context.render(game_frame);
        }
        return last;
    };
    CHECK(step(changed, 5) == step(fixed, 5));
    set_active(changed, "pause", 1);
    CHECK(step(changed, 10) != step(fixed, 10));
    set_active(changed, "pause", 0);
    // 50 ms of the fade, then at most 5 ms to turn the filters off.
    static_cast<void>(step(changed, 6));
    static_cast<void>(step(fixed, 6));
    CHECK(step(changed, 1) == step(fixed, 1));
}

TEST_CASE("snapshot fades a low-pass filter in octaves, from the cutoff of the bus") {
    MixContext context;
    load(context, "[bus.sfx]\nlow_pass_hz = 8000\n[bus.music]\n[bus.dialog]\n"
                  "[snapshot.pause]\nfade_ms = 400\n[snapshot.pause.bus.sfx]\nlow_pass_hz = 500\n");
    REQUIRE(context.play("tone") != 0);
    context.update();
    context.skip(4800);
    set_active(context, "pause", 1);
    // Four octaves in 40 game frames. The level of a game frame is the one at
    // its middle.
    const auto expected = [](double octaves) {
        return decibels(butterworth_gain(FilterShape::low_pass, 1000.0,
                                         8000.0 * std::exp2(-octaves), mix_sample_rate));
    };
    CHECK(count_wrong(
              tone_levels(context, 1000.0, 40),
              [&](double frame) { return expected((frame - 0.5) / 10.0); }, 0.2) == 0);
    CHECK(count_wrong(
              tone_levels(context, 1000.0, 5), [&](double) { return expected(4.0); }, 0.2) == 0);
    set_active(context, "pause", 0);
    CHECK(count_wrong(
              tone_levels(context, 1000.0, 40),
              [&](double frame) { return expected(4.0 - ((frame - 0.5) / 10.0)); }, 0.2) == 0);
}

TEST_CASE("snapshot fades in filters that the bus does not have, from fully open") {
    MixContext context;
    load(context, std::string(buses) + "[snapshot.low]\nfade_ms = 100\n"
                                       "[snapshot.low.bus.sfx]\nlow_pass_hz = 1000\n"
                                       "[snapshot.high]\nfade_ms = 100\n"
                                       "[snapshot.high.bus.sfx]\nhigh_pass_hz = 4000\n");
    REQUIRE(context.play("high") != 0);
    const auto level = [](FilterShape shape, double cutoff) {
        return decibels(butterworth_gain(shape, 4000.0, cutoff, mix_sample_rate));
    };
    CHECK(std::abs(tone_levels(context, 4000.0, 3).back()) < 0.001);
    set_active(context, "low", 1);
    std::vector<double> levels = tone_levels(context, 4000.0, 15);
    // From 21600 Hz. The middles of these game frames are at 0.45 and 0.55 of
    // the fade.
    for (const std::size_t frame : {4U, 5U}) {
        const double part = (static_cast<double>(frame) + 0.5) / 10.0;
        const double cutoff = 21600.0 * std::pow(1000.0 / 21600.0, part);
        CHECK(std::abs(levels[frame] - level(FilterShape::low_pass, cutoff)) < 0.3);
    }
    CHECK(std::abs(levels.back() - level(FilterShape::low_pass, 1000.0)) < 0.05);
    set_active(context, "low", 0);
    CHECK(std::abs(tone_levels(context, 4000.0, 15).back()) < 0.001);
    set_active(context, "high", 1);
    levels = tone_levels(context, 4000.0, 15);
    // From 10 Hz: the middle of the fade is at 200 Hz.
    CHECK(std::abs(levels[4] - level(FilterShape::high_pass, 200.0)) < 0.05);
    CHECK(std::abs(levels.back() - level(FilterShape::high_pass, 4000.0)) < 0.05);
    set_active(context, "high", 0);
    CHECK(std::abs(tone_levels(context, 4000.0, 15).back()) < 0.001);
}

TEST_CASE("snapshot changes the decay time and the damping of a reverb, and gives them back") {
    MixContext context;
    load(context, "[bus.sfx.reverb]\ndecay_seconds = 8\ndamping = 0\n[bus.music]\n[bus.dialog]\n"
                  "[snapshot.dry]\nfade_ms = 100\n"
                  "[snapshot.dry.bus.sfx.reverb]\ndecay_seconds = 0.2\ndamping = 1\n");
    // The energy of the echoes in 0.1 s, one second after a sound.
    const auto late_energy = [&] {
        const rkau_instance sound = context.play("high");
        CHECK(sound != 0);
        static_cast<void>(gains_after(context, 50));
        CHECK(rkau_instance_stop(context.get(), sound, 0.0F) == RKAU_OK);
        context.update();
        context.skip(48000);
        double energy = 0.0;
        for (const float sample : context.render_left(4800)) {
            energy += static_cast<double>(sample) * static_cast<double>(sample);
        }
        // To silence, for the next sound.
        context.skip(std::size_t{48000} * 40);
        return energy;
    };
    const double long_decay = late_energy();
    set_active(context, "dry", 1);
    static_cast<void>(gains_after(context, 12));
    const double short_decay = late_energy();
    set_active(context, "dry", 0);
    static_cast<void>(gains_after(context, 12));
    const double again = late_energy();
    CHECK(long_decay > 1e-3);
    CHECK(short_decay < long_decay * 1e-6);
    CHECK(std::abs(again - long_decay) < long_decay * 0.01);
}

TEST_CASE("snapshots that are active set their values in priority order, the highest last") {
    // The order of the file and of the calls is not the one of the priority.
    MixContext context;
    load(context, std::string(buses) + "[snapshot.pause]\nfade_ms = 0\npriority = 200\n"
                                       "[snapshot.pause.bus.sfx]\nvolume_db = -20\n"
                                       "[snapshot.water]\nfade_ms = 0\npriority = 100\n"
                                       "[snapshot.water.bus.sfx]\nvolume_db = -6\n"
                                       "[snapshot.water.bus.music]\nvolume_db = -12\n");
    REQUIRE(context.play("one") != 0);
    context.update();
    const auto level = [&] { return decibels(gains_after(context, 2).back()); };
    set_active(context, "pause", 1);
    CHECK(std::abs(level() + 20.0) < 0.001);
    set_active(context, "water", 1);
    CHECK(std::abs(level() + 20.0) < 0.001);
    set_active(context, "pause", 0);
    CHECK(std::abs(level() + 6.0) < 0.001);
    set_active(context, "pause", 1);
    CHECK(std::abs(level() + 20.0) < 0.001);
    set_active(context, "water", 0);
    CHECK(std::abs(level() + 20.0) < 0.001);
    set_active(context, "pause", 0);
    CHECK(std::abs(level()) < 0.001);
}

TEST_CASE("snapshots with the same priority apply in file order") {
    MixContext context;
    load(context, std::string(buses) + "[snapshot.b]\nfade_ms = 0\n"
                                       "[snapshot.b.bus.sfx]\nvolume_db = -6\n"
                                       "[snapshot.a]\nfade_ms = 0\n"
                                       "[snapshot.a.bus.sfx]\nvolume_db = -20\n");
    REQUIRE(context.play("one") != 0);
    set_active(context, "a", 1);
    set_active(context, "b", 1);
    CHECK(std::abs(decibels(gains_after(context, 2).back()) + 20.0) < 0.001);
}

TEST_CASE("snapshots blend by their own fades, each over the result of the ones before") {
    MixContext context;
    load(context, std::string(buses) + "[snapshot.water]\nfade_ms = 400\npriority = 1\n"
                                       "[snapshot.water.bus.sfx]\nvolume_db = -20\n"
                                       "[snapshot.boost]\nfade_ms = 200\npriority = 2\n"
                                       "[snapshot.boost.bus.sfx]\nvolume_db = 6\n");
    REQUIRE(context.play("one") != 0);
    context.update();
    const double boost = gain(6.0);
    set_active(context, "water", 1);
    static_cast<void>(gains_after(context, 10));
    set_active(context, "boost", 1);
    // The water goes on from a quarter of its fade.
    CHECK(count_wrong(gains_after(context, 40), [&](double frame) {
              const double water = std::lerp(1.0, 0.1, std::min((frame + 10.0) / 40.0, 1.0));
              return std::lerp(water, boost, std::min(frame / 20.0, 1.0));
          }) == 0);
    // The end of the lower snapshot is silent under the higher one.
    set_active(context, "water", 0);
    CHECK(count_wrong(gains_after(context, 45), [&](double) { return boost; }) == 0);
    set_active(context, "boost", 0);
    CHECK(count_wrong(gains_after(context, 20),
                      [&](double frame) { return std::lerp(boost, 1.0, frame / 20.0); }) == 0);
}

TEST_CASE("snapshot changes only the buses and the values that it names") {
    MixContext context;
    load(context, "[bus.sfx]\nvolume_db = -6\n[bus.music]\nvolume_db = -3\n[bus.dialog]\n"
                  "[snapshot.pause]\nfade_ms = 0\n[snapshot.pause.bus.sfx]\nlow_pass_hz = 500\n");
    REQUIRE(context.play("music") != 0);
    REQUIRE(context.play("one") != 0);
    set_active(context, "pause", 1);
    // A low-pass filter keeps a constant level.
    CHECK(std::abs(gains_after(context, 20).back() - gain(-3.0) - gain(-6.0)) < 1e-5);
}

TEST_CASE("snapshot on the master bus and on a parent changes the buses below") {
    MixContext context;
    load(context, "[bus.game]\n[bus.sfx]\nparent = 'game'\n[bus.music]\n[bus.dialog]\n"
                  "[snapshot.pause]\nfade_ms = 0\n[snapshot.pause.bus.game]\nvolume_db = -20\n"
                  "[snapshot.mute]\nfade_ms = 0\n[snapshot.mute.bus.master]\nvolume_db = -40\n");
    REQUIRE(context.play("one") != 0);
    set_active(context, "pause", 1);
    CHECK(std::abs(decibels(gains_after(context, 2).back()) + 20.0) < 0.001);
    set_active(context, "mute", 1);
    CHECK(std::abs(decibels(gains_after(context, 2).back()) + 60.0) < 0.001);
}

TEST_CASE("snapshot that turns off in the middle of its fade goes back from there") {
    MixContext context;
    load(context, std::string(buses) + "[snapshot.pause]\nfade_ms = 200\n"
                                       "[snapshot.pause.bus.sfx]\nvolume_db = -20\n");
    REQUIRE(context.play("one") != 0);
    context.update();
    set_active(context, "pause", 1);
    static_cast<void>(gains_after(context, 5));
    set_active(context, "pause", 0);
    CHECK(count_wrong(gains_after(context, 10), [](double frame) {
              return std::lerp(1.0, 0.1, std::max(5.0 - frame, 0.0) / 20.0);
          }) == 0);
    // On and off between two updates, and a second "on", change nothing.
    set_active(context, "pause", 1);
    set_active(context, "pause", 0);
    CHECK(count_wrong(gains_after(context, 3), [](double) { return 1.0; }) == 0);
    set_active(context, "pause", 1);
    static_cast<void>(gains_after(context, 5));
    set_active(context, "pause", 1);
    CHECK(count_wrong(gains_after(context, 10),
                      [](double frame) { return std::lerp(1.0, 0.1, (5.0 + frame) / 20.0); }) == 0);
}

TEST_CASE("snapshot fade is a smooth line inside each game frame and does not click") {
    MixContext context;
    load(context, std::string(buses) + "[snapshot.pause]\nfade_ms = 500\n"
                                       "[snapshot.pause.bus.sfx]\nvolume_db = -60\n"
                                       "[snapshot.cut]\nfade_ms = 0\n"
                                       "[snapshot.cut.bus.sfx]\nvolume_db = -60\n");
    REQUIRE(context.play("one") != 0);
    context.update();
    const auto play = [&] {
        std::vector<float> all;
        for (int frame = 0; frame < 30; ++frame) {
            context.update(0.02F);
            const std::vector<float> part = context.render_left(960);
            all.insert(all.end(), part.begin(), part.end());
        }
        return all;
    };
    set_active(context, "pause", 1);
    // From 1 to 0.001 in 24000 frames.
    CHECK(largest_step(play()) < 1.01F / 24000.0F);
    set_active(context, "pause", 0);
    CHECK(largest_step(play()) < 1.01F / 24000.0F);
    // With no fade, over 5 ms.
    set_active(context, "cut", 1);
    const std::vector<float> cut = play();
    CHECK(cut[0] > 1.0F - (1.01F / 240.0F));
    CHECK(largest_step(cut) < 1.01F / 240.0F);
    CHECK(std::abs(cut[240] - 0.001F) < 1e-5F);
}

TEST_CASE("snapshot fade follows the game time: none while it stands, 100 ms at most at once") {
    MixContext context;
    load(context, std::string(buses) + "[snapshot.pause]\nfade_ms = 400\n"
                                       "[snapshot.pause.bus.sfx]\nvolume_db = -20\n"
                                       "[snapshot.cut]\nfade_ms = 0\n"
                                       "[snapshot.cut.bus.sfx]\nvolume_db = -40\n");
    REQUIRE(context.play("one") != 0);
    context.update();
    set_active(context, "pause", 1);
    const auto level_after = [&](float seconds) {
        context.update(seconds);
        return static_cast<double>(context.render_left(4800).back());
    };
    CHECK(level_after(0.0F) == 1.0);
    CHECK(level_after(0.0F) == 1.0);
    CHECK(std::abs(level_after(2.0F) - std::lerp(1.0, 0.1, 0.25)) < 1e-5);
    CHECK(std::abs(level_after(0.05F) - std::lerp(1.0, 0.1, 0.375)) < 1e-5);
    CHECK(std::abs(level_after(0.0F) - std::lerp(1.0, 0.1, 0.375)) < 1e-5);
    // A snapshot with no fade needs no game time.
    set_active(context, "cut", 1);
    CHECK(std::abs(level_after(0.0F) - 0.01) < 1e-5);
}

TEST_CASE("snapshot has a fade of 500 ms when the file gives none") {
    MixContext context;
    load(context, std::string(buses) + "[snapshot.pause.bus.sfx]\nvolume_db = -20\n");
    REQUIRE(context.play("one") != 0);
    context.update();
    set_active(context, "pause", 1);
    CHECK(count_wrong(gains_after(context, 60), [](double frame) {
              return std::lerp(1.0, 0.1, std::min(frame / 50.0, 1.0));
          }) == 0);
}

TEST_CASE("snapshot fades while its bus is silent, so a later sound has the new values") {
    struct Case {
        std::string_view from;
        std::string_view end;
    };
    // One value each: another one that moves would keep the bus awake.
    for (const Case& test : {
             Case{.from = "volume_db = 0\n", .end = "volume_db = -20\n"},
             Case{.from = "", .end = "low_pass_hz = 1000\n"},
             Case{.from = "", .end = "high_pass_hz = 3000\n"},
             Case{.from = "reverb.damping = 0\n", .end = "reverb.damping = 1\n"},
         }) {
        MixContext faded;
        MixContext fixed;
        const std::string rest = "[bus.music]\n[bus.dialog]\n";
        load(faded, "[bus.sfx]\n" + std::string(test.from) + rest +
                        "[snapshot.pause]\nfade_ms = 100\n[snapshot.pause.bus.sfx]\n" +
                        std::string(test.end));
        load(fixed, "[bus.sfx]\n" + std::string(test.end) + rest);
        set_active(faded, "pause", 1);
        // The whole fade in one update, then the output of its time.
        faded.update(0.1F);
        fixed.update(0.1F);
        faded.skip(4800);
        fixed.skip(4800);
        REQUIRE(faded.play("high") != 0);
        REQUIRE(fixed.play("high") != 0);
        faded.update();
        fixed.update();
        // From the first frame on.
        CHECK(count_differences(faded.render(9600), fixed.render(9600), 1e-5F) == 0);
    }
}

TEST_CASE("snapshot volume and ducking work on top of each other") {
    MixContext context;
    load(context, std::string(buses) +
                      "[[ducking]]\nwhen = 'dialog'\ntarget = 'sfx'\namount_db = 10\n"
                      "attack_ms = 0\nrelease_ms = 0\n"
                      "[snapshot.pause]\nfade_ms = 0\n"
                      "[snapshot.pause.bus.sfx]\nvolume_db = -20\n");
    REQUIRE(context.play("one") != 0);
    const rkau_instance line = context.play("line");
    REQUIRE(line != 0);
    set_active(context, "pause", 1);
    CHECK(std::abs(decibels(gains_after(context, 3).back()) + 30.0) < 0.001);
    REQUIRE(rkau_instance_stop(context.get(), line, 0.0F) == RKAU_OK);
    CHECK(std::abs(decibels(gains_after(context, 3).back()) + 20.0) < 0.001);
}

TEST_CASE("snapshot turned on before the first update after the load fades from there") {
    MixContext context;
    context.host.files.add("one.wav", "");
    load(context, std::string(buses) + "[snapshot.pause]\nfade_ms = 100\n"
                                       "[snapshot.pause.bus.sfx]\nvolume_db = -20\n");
    set_active(context, "pause", 1);
    REQUIRE(context.play("one") != 0);
    CHECK(count_wrong(gains_after(context, 12), [](double frame) {
              return std::lerp(1.0, 0.1, std::min(frame / 10.0, 1.0));
          }) == 0);
}

TEST_CASE("snapshot with no values has an id and changes nothing") {
    MixContext context;
    load(context, std::string(buses) + "[snapshot.empty]\n");
    REQUIRE(context.play("one") != 0);
    set_active(context, "empty", 1);
    CHECK(count_wrong(gains_after(context, 60), [](double) { return 1.0; }) == 0);
}

TEST_CASE("snapshot find gives an id for each name, and bad arguments give errors") {
    MixContext context;
    rkau_snapshot_id snapshot = 7;
    CHECK(rkau_snapshot_find(context.get(), "pause", 5, &snapshot) == RKAU_ERROR_NOT_FOUND);
    CHECK(snapshot == 0);
    CHECK(rkau_snapshot_set_active(context.get(), 1, 1) == RKAU_ERROR_INVALID_ARGUMENT);
    load(context, std::string(buses) + "[snapshot.pause]\n[snapshot.water]\npriority = 1\n");
    const rkau_snapshot_id pause = find(context, "pause");
    const rkau_snapshot_id water = find(context, "water");
    CHECK(pause != 0);
    CHECK(water != 0);
    CHECK(pause != water);
    CHECK(rkau_snapshot_find(context.get(), "pause!", 5, &snapshot) == RKAU_OK);
    CHECK(snapshot == pause);
    for (const std::string_view name : {"", "paus", "sfx", "master"}) {
        snapshot = 7;
        CHECK(rkau_snapshot_find(context.get(), name.data(), name.size(), &snapshot) ==
              RKAU_ERROR_NOT_FOUND);
        CHECK(snapshot == 0);
    }
    snapshot = 7;
    CHECK(rkau_snapshot_find(context.get(), nullptr, 5, &snapshot) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(snapshot == 0);
    snapshot = 7;
    CHECK(rkau_snapshot_find(nullptr, "pause", 5, &snapshot) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(snapshot == 0);
    CHECK(rkau_snapshot_find(context.get(), "pause", 5, nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_snapshot_set_active(nullptr, pause, 1) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_snapshot_set_active(context.get(), 0, 1) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_snapshot_set_active(context.get(), 3, 1) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_snapshot_set_active(context.get(), pause, 2) == RKAU_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("snapshot values all arrive through a queue with one place, and sounds still start") {
    // One command for each update.
    MixContext context(2, 1);
    load(context, std::string(buses) + "[snapshot.pause]\nfade_ms = 200\n"
                                       "[snapshot.pause.bus.sfx]\nvolume_db = -20\n"
                                       "low_pass_hz = 1000\n"
                                       "[snapshot.pause.bus.music]\nvolume_db = -20\n"
                                       "[snapshot.pause.bus.dialog]\nvolume_db = -20\n");
    REQUIRE(context.play("music") != 0);
    static_cast<void>(gains_after(context, 5));
    set_active(context, "pause", 1);
    static_cast<void>(gains_after(context, 5));
    const rkau_instance one = context.play("one");
    REQUIRE(one != 0);
    static_cast<void>(gains_after(context, 3));
    // Both sounds play.
    CHECK(gains_after(context, 1).back() > 1.0);
    static_cast<void>(gains_after(context, 60));
    CHECK(std::abs(gains_after(context, 60).back() - 0.2) < 1e-5);
}

TEST_CASE("snapshot keeps its ramp while it waits for a place in the queue") {
    MixContext context(2, 1);
    load(context, std::string(buses) + "[snapshot.pause]\nfade_ms = 200\n"
                                       "[snapshot.pause.bus.sfx]\nvolume_db = -40\n");
    REQUIRE(context.play("one") != 0);
    static_cast<void>(gains_after(context, 5));
    set_active(context, "pause", 1);
    // The start takes the place, so the fade waits over two updates.
    REQUIRE(context.play("line") != 0);
    context.update(0.1F);
    context.update(0.001F);
    context.skip(48);
    context.update(0.001F);
    CHECK(context.render_left(game_frame).back() > 0.8F);
}

TEST_CASE("snapshot load out of memory at each allocation changes nothing and leaks nothing") {
    constexpr std::string_view mix = "[bus.sfx.reverb]\n[bus.music]\n[snapshot.pause.bus.sfx]\n"
                                     "volume_db = -20\nreverb.damping = 1\n"
                                     "[snapshot.water.bus.music]\nvolume_db = -20\n";
    std::size_t failures = 0;
    bool loaded = false;
    while (!loaded) {
        MixContext context;
        const std::size_t live_before = context.host.allocator.live_allocations();
        context.host.allocator.fail_after(failures);
        const rkau_result result = context.load_mix(mix);
        context.host.allocator.fail_after(1000000);
        loaded = result == RKAU_OK;
        if (!loaded) {
            ++failures;
            CHECK(result == RKAU_ERROR_OUT_OF_MEMORY);
            CHECK(context.host.allocator.live_allocations() == live_before);
            rkau_snapshot_id snapshot = 0;
            CHECK(rkau_snapshot_find(context.get(), "pause", 5, &snapshot) == RKAU_ERROR_NOT_FOUND);
            // A later load works.
            CHECK(context.load_mix(mix) == RKAU_OK);
        }
        CHECK(find(context, "pause") != 0);
        rkau_context_destroy(context.context);
        context.context = nullptr;
        CHECK(context.host.allocator.live_allocations() == 0);
        CHECK(context.host.allocator.errors() == 0);
    }
    CHECK(failures > 15);
}

TEST_CASE("snapshot fades, updates and renders allocate nothing") {
    MixContext context;
    load(context, "[bus.sfx.reverb]\n[bus.music]\n[bus.dialog]\n"
                  "[snapshot.pause]\nfade_ms = 200\n[snapshot.pause.bus.sfx]\nvolume_db = -20\n"
                  "low_pass_hz = 500\nhigh_pass_hz = 100\n"
                  "reverb = { decay_seconds = 4, damping = 1 }\n");
    REQUIRE(context.play("tone") != 0);
    const rkau_snapshot_id pause = find(context, "pause");
    context.update();
    std::vector<float> output(game_frame * 2);
    const std::size_t host_before = context.host.allocator.total_allocations();
    const std::size_t new_before = rakit::test::global_new_calls();
    for (std::uint32_t call = 0; call < 100; ++call) {
        rkau_snapshot_set_active(context.get(), pause, (call / 30) % 2);
        context.update(0.01F);
        rkau_context_render(context.get(), output.data(), game_frame);
    }
    CHECK(context.host.allocator.total_allocations() == host_before);
    CHECK(rakit::test::global_new_calls() == new_before);
}
