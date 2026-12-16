// Tests of rkau_file_changed for event files through the C API.
#include "global_new_counter.hpp"
#include "golden_wav.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "reload_support.hpp"
#include "test_host.hpp"
#include "tone_measure.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::amplitude_at;
using rakit::test::change_file;
using rakit::test::constant_wav;
using rakit::test::decibels;
using rakit::test::file_changed;
using rakit::test::gain_of;
using rakit::test::game_frame;
using rakit::test::largest_step;
using rakit::test::level_after_frame;
using rakit::test::matches_golden_wav;
using rakit::test::MixContext;
using rakit::test::near;
using rakit::test::WavAudio;

namespace {

rkau_event_id find_event(const MixContext& context, std::string_view name) {
    rkau_event_id event = 0;
    rkau_event_find(context.get(), name.data(), name.size(), &event);
    return event;
}

rkau_param_id find_param(const MixContext& context, std::string_view name) {
    rkau_param_id param = 0;
    rkau_param_find(context.get(), name.data(), name.size(), &param);
    return param;
}

rkau_instance_state state_of(const MixContext& context, rkau_instance instance) {
    rkau_instance_state state = RKAU_INSTANCE_STATE_ENDED;
    rkau_instance_get_state(context.get(), instance, &state);
    return state;
}

// An event "one" with `keys` that loops the value 1, so that the output is
// the gain of the event.
std::string one_event(std::string_view keys) {
    return "[events.one]\nsounds = ['one.wav']\nloop = true\n" + std::string(keys);
}

// A context that plays the event "one" with `keys`, after one game frame.
struct Playing {
    explicit Playing(std::string_view keys) {
        context.host.files.add("one.wav", constant_wav(1.0, 4800));
        REQUIRE(context.load_events(one_event(keys)) == RKAU_OK);
        instance = context.play("one");
        REQUIRE(instance != 0);
        before = level_after_frame(context);
    }
    [[nodiscard]] rkau_result change(std::string_view keys) {
        return change_file(context, "events.toml", one_event(keys));
    }

    MixContext context;
    rkau_instance instance = 0;
    // The level before the change.
    double before = 0.0;
};

} // namespace

TEST_CASE("a changed event volume reaches the loop that plays (golden)") {
    MixContext context;
    REQUIRE(context.load_events("[events.tone]\nsounds = ['tone.wav']\nloop = true\n") == RKAU_OK);
    REQUIRE(context.play("tone") != 0);
    WavAudio audio{.sample_rate = 48000, .channel_count = 2, .samples = {}};
    const auto render = [&](std::size_t frames) {
        const std::vector<float> samples = context.render(frames);
        audio.samples.insert(audio.samples.end(), samples.begin(), samples.end());
    };
    context.update();
    render(2400);
    REQUIRE(change_file(context, "events.toml",
                        "[events.tone]\nsounds = ['tone.wav']\nloop = true\nvolume_db = -12\n") ==
            RKAU_OK);
    // The player hears the change from the next update on.
    render(600);
    context.update();
    render(1800);
    CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "reload_event_volume", audio));
    CHECK(context.host.diagnostics.text().empty());
}

TEST_CASE("a changed pitch reaches the loop that plays") {
    MixContext context;
    REQUIRE(context.load_events("[events.tone]\nsounds = ['tone.wav']\nloop = true\n") == RKAU_OK);
    REQUIRE(context.play("tone") != 0);
    context.update();
    context.skip(480);
    REQUIRE(change_file(context, "events.toml",
                        "[events.tone]\nsounds = ['tone.wav']\nloop = true\n"
                        "pitch_semitones = 12\n") == RKAU_OK);
    context.update();
    const std::vector<float> samples = context.render_left(4800);
    CHECK(near(amplitude_at(samples, 2000.0, 0), 0.5));
    CHECK(amplitude_at(samples, 1000.0, 0) < 1e-3);
}

TEST_CASE("a random volume keeps its place in the range of the changed file") {
    Playing playing("volume_db = [-20, 0]\n");
    const double place = (decibels(playing.before) + 20.0) / 20.0;
    REQUIRE(place > 0.0);
    REQUIRE(place < 1.0);
    REQUIRE(playing.change("volume_db = [-40, -30]\n") == RKAU_OK);
    CHECK(near(level_after_frame(playing.context), gain_of(-40.0 + (10.0 * place))));
    // Also over a file with one value.
    REQUIRE(playing.change("volume_db = -6\n") == RKAU_OK);
    CHECK(near(level_after_frame(playing.context), gain_of(-6.0)));
    REQUIRE(playing.change("volume_db = [-20, 0]\n") == RKAU_OK);
    CHECK(near(level_after_frame(playing.context), playing.before));
}

TEST_CASE("a volume that gets a range goes to the middle of it") {
    Playing playing("volume_db = -6\n");
    REQUIRE(playing.change("volume_db = [-20, -10]\n") == RKAU_OK);
    CHECK(near(level_after_frame(playing.context), gain_of(-15.0)));
}

TEST_CASE("changed curves and parameters reach the instances that play") {
    constexpr std::string_view curve = "[[events.one.curves]]\nparam = 'speed'\n"
                                       "target = 'volume_db'\npoints = [[0, -20], [10, 0]]\n";
    Playing playing("params.speed = { range = [0, 10], default = 5 }\n" + std::string(curve));
    CHECK(near(playing.before, gain_of(-10.0)));

    // A value that the game did not set moves to the new default.
    REQUIRE(playing.change("params.speed = { range = [0, 10], default = 8 }\n" +
                           std::string(curve)) == RKAU_OK);
    CHECK(near(level_after_frame(playing.context), gain_of(-4.0)));

    // The points of the curve change.
    REQUIRE(playing.change("params.speed = { range = [0, 10], default = 8 }\n"
                           "[[events.one.curves]]\nparam = 'speed'\ntarget = 'volume_db'\n"
                           "points = [[0, -10], [10, 0]]\n") == RKAU_OK);
    CHECK(near(level_after_frame(playing.context), gain_of(-2.0)));

    // A value that the game set stays, inside the new range.
    const rkau_param_id speed = find_param(playing.context, "speed");
    REQUIRE(rkau_instance_set_param(playing.context.get(), playing.instance, speed, 6.0F) ==
            RKAU_OK);
    REQUIRE(playing.change("params.speed = { range = [0, 10], default = 1 }\n" +
                           std::string(curve)) == RKAU_OK);
    CHECK(near(level_after_frame(playing.context), gain_of(-8.0)));
    REQUIRE(playing.change("params.speed = { range = [0, 4], default = 1 }\n"
                           "[[events.one.curves]]\nparam = 'speed'\ntarget = 'volume_db'\n"
                           "points = [[0, -20], [4, -12]]\n") == RKAU_OK);
    CHECK(near(level_after_frame(playing.context), gain_of(-12.0)));

    // Without the parameter, its curve is gone too.
    REQUIRE(playing.change("") == RKAU_OK);
    CHECK(near(level_after_frame(playing.context), 1.0));
}

TEST_CASE("a parameter value of an event stays over a reload") {
    constexpr std::string_view curve = "[[events.one.curves]]\nparam = 'speed'\n"
                                       "target = 'volume_db'\npoints = [[0, -20], [10, 0]]\n";
    MixContext context;
    context.host.files.add("one.wav", constant_wav(1.0, 4800));
    REQUIRE(context.load_events(
                one_event("params.speed = { range = [0, 10] }\n" + std::string(curve))) == RKAU_OK);
    REQUIRE(rkau_event_set_param(context.get(), find_event(context, "one"),
                                 find_param(context, "speed"), 5.0F) == RKAU_OK);
    REQUIRE(change_file(context, "events.toml",
                        one_event("params.speed = { range = [0, 10], default = 1 }\n" +
                                  std::string(curve))) == RKAU_OK);
    REQUIRE(context.play("one") != 0);
    CHECK(near(level_after_frame(context), gain_of(-10.0)));
}

TEST_CASE("a filter curve that comes and goes does not click") {
    constexpr std::string_view event = "[events.tone]\nsounds = ['tone.wav']\nloop = true\n"
                                       "params.open = { range = [0, 1], default = 0 }\n";
    constexpr std::string_view curve = "[[events.tone.curves]]\nparam = 'open'\n"
                                       "target = 'low_pass_hz'\npoints = [[0, 250], [1, 8000]]\n";
    MixContext context;
    REQUIRE(context.load_events(event) == RKAU_OK);
    REQUIRE(context.play("tone") != 0);
    context.update();
    const float tone_step = largest_step(context.render_left(960));

    REQUIRE(change_file(context, "events.toml", std::string(event) + std::string(curve)) ==
            RKAU_OK);
    context.update();
    CHECK(largest_step(context.render_left(960)) < tone_step * 1.1F);
    context.skip(4800);
    const double filtered = amplitude_at(context.render_left(4800), 1000.0, 0);
    CHECK(std::abs(decibels(filtered / 0.5) -
                   decibels(rakit::test::butterworth_gain(rakit::test::FilterShape::low_pass,
                                                          1000.0, 250.0, 48000.0))) < 0.1);

    REQUIRE(change_file(context, "events.toml", event) == RKAU_OK);
    context.update();
    CHECK(largest_step(context.render_left(960)) < tone_step * 1.1F);
    CHECK(near(amplitude_at(context.render_left(4800), 1000.0, 0), 0.5));
}

namespace {

// A context that plays the event "one" on the bus "loud" (-6 dB) of a mix
// that also has the bus "quiet" (-20 dB).
struct PlayingOnBus {
    PlayingOnBus() {
        context.host.files.add("one.wav", constant_wav(1.0, 4800));
        REQUIRE(context.load_mix("[bus.loud]\nvolume_db = -6\n[bus.quiet]\nvolume_db = -20\n") ==
                RKAU_OK);
        REQUIRE(context.load_events(one_event("bus = 'loud'\n")) == RKAU_OK);
        instance = context.play("one");
        REQUIRE(near(level_after_frame(context), gain_of(-6.0)));
    }
    void move_to(std::string_view bus) {
        REQUIRE(change_file(context, "events.toml",
                            one_event("bus = '" + std::string(bus) + "'\n")) == RKAU_OK);
    }
    void pause(std::string_view bus, std::uint32_t paused) const {
        REQUIRE(rkau_bus_set_paused(context.get(), context.bus(bus), paused) == RKAU_OK);
    }

    MixContext context;
    rkau_instance instance = 0;
};

} // namespace

TEST_CASE("a changed bus moves the instances that play without a click") {
    PlayingOnBus playing;
    playing.move_to("quiet");
    playing.context.update();
    const std::vector<float> samples = playing.context.render_left(960);
    // The voice fades out and in over 5 ms each.
    CHECK(largest_step(samples) < 1.5F / 240.0F);
    CHECK(near(static_cast<double>(samples.back()), gain_of(-20.0)));
    CHECK(playing.context.host.diagnostics.text().empty());
}

TEST_CASE("an instance pauses with the bus that it moved to") {
    PlayingOnBus playing;
    playing.move_to("quiet");
    playing.pause("loud", 1);
    static_cast<void>(level_after_frame(playing.context));
    CHECK(near(level_after_frame(playing.context), gain_of(-20.0)));
    playing.pause("quiet", 1);
    static_cast<void>(level_after_frame(playing.context));
    CHECK(near(level_after_frame(playing.context), 0.0));
    CHECK(state_of(playing.context, playing.instance) == RKAU_INSTANCE_STATE_VIRTUAL);

    // A move from a paused bus to one that plays.
    playing.pause("loud", 0);
    playing.move_to("loud");
    static_cast<void>(level_after_frame(playing.context));
    CHECK(near(level_after_frame(playing.context), gain_of(-6.0)));
    CHECK(state_of(playing.context, playing.instance) == RKAU_INSTANCE_STATE_PLAYING);
}

TEST_CASE("a virtual instance on a bus that changes stops and goes on with its new bus") {
    MixContext context;
    REQUIRE(context.load_mix("[bus.sfx]\n[bus.menu]\n") == RKAU_OK);
    constexpr std::string_view quiet = "[events.ramp]\nsounds = ['ramp.wav']\nvolume_db = -96\n";
    REQUIRE(context.load_events(std::string(quiet) + "bus = 'sfx'\n") == RKAU_OK);
    const rkau_instance instance = context.play("ramp");
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("menu"), 1) == RKAU_OK);
    context.update();
    context.skip(1000);
    REQUIRE(state_of(context, instance) == RKAU_INSTANCE_STATE_VIRTUAL);

    // On the paused bus, its position stays at frame 1000.
    REQUIRE(change_file(context, "events.toml", std::string(quiet) + "bus = 'menu'\n") == RKAU_OK);
    context.update();
    context.skip(2000);
    REQUIRE(change_file(context, "events.toml",
                        "[events.ramp]\nsounds = ['ramp.wav']\nbus = 'sfx'\n") == RKAU_OK);
    context.update();
    const std::vector<float> samples = context.render_left(480);
    CHECK(state_of(context, instance) == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(
        near(static_cast<double>(samples.back()), static_cast<double>(rakit::test::ramp_at(1479))));
}

TEST_CASE("a changed fade out reaches the instances that play") {
    MixContext context;
    context.host.files.add("one.wav", constant_wav(1.0, 4800));
    REQUIRE(context.load_events(one_event("fade_out = 0\n")) == RKAU_OK);
    const rkau_instance instance = context.play("one");
    static_cast<void>(level_after_frame(context));
    REQUIRE(change_file(context, "events.toml", one_event("fade_out = 0.1\n")) == RKAU_OK);
    REQUIRE(rkau_instance_stop(context.get(), instance, RKAU_FADE_EVENT) == RKAU_OK);
    context.update();
    const std::vector<float> fade = context.render_left(4800);
    CHECK(std::abs(static_cast<double>(fade[2399]) - 0.5) < 1e-3);
    CHECK(fade[4799] == 0.0F);
}

TEST_CASE("a changed priority counts for the instances that play") {
    MixContext unused;
    rkau_context_desc desc = unused.host.context_desc();
    desc.max_voices = 1;
    rakit::test::MemoryFiles& files = unused.host.files;
    files.add("one.wav", constant_wav(1.0, 4800));
    files.add("two.wav", constant_wav(0.5, 4800));
    const auto events = [](int priority) {
        return "[events.one]\nsounds = ['one.wav']\nloop = true\npriority = 100\n"
               "[events.two]\nsounds = ['two.wav']\nloop = true\npriority = " +
               std::to_string(priority) + "\n";
    };
    files.add("events.toml", events(50));
    const rakit::test::TestContext context(desc);
    REQUIRE(rkau_event_file_load(context.get(), "events.toml", 11) == RKAU_OK);
    for (const rkau_event_id event : {1U, 2U}) {
        REQUIRE(rkau_event_play(context.get(), event, nullptr) == RKAU_OK);
    }
    const auto level = [&] {
        std::vector<float> samples(960);
        rkau_context_update(context.get(), 0.01F);
        rkau_context_render(context.get(), samples.data(), 480);
        rkau_context_update(context.get(), 0.01F);
        rkau_context_render(context.get(), samples.data(), 480);
        return static_cast<double>(samples.back());
    };
    CHECK(near(level(), 1.0));
    files.add("events.toml", events(200));
    REQUIRE(rkau_file_changed(context.get(), "events.toml", 11) == RKAU_OK);
    CHECK(near(level(), 0.5));
}

TEST_CASE("the other keys of a changed event apply from the next play") {
    MixContext context;
    context.host.files.add("one.wav", constant_wav(1.0, 4800));
    context.host.files.add("half.wav", constant_wav(0.5, 4800));
    REQUIRE(context.load_events(one_event("")) == RKAU_OK);
    const rkau_instance first = context.play("one");
    static_cast<void>(level_after_frame(context));
    REQUIRE(change_file(context, "events.toml",
                        "[events.one]\nsounds = ['half.wav']\nmax_instances = 2\n") == RKAU_OK);
    // The old instance still loops the old sound.
    for (int frame = 0; frame < 12; ++frame) {
        CHECK(near(level_after_frame(context), 1.0));
    }
    // The new one plays the new sound once.
    const rkau_instance second = context.play("one");
    REQUIRE(second != 0);
    CHECK(near(level_after_frame(context), 1.5));
    CHECK(context.play("one") == 0);
    for (int frame = 0; frame < 10; ++frame) {
        static_cast<void>(level_after_frame(context));
    }
    CHECK(near(level_after_frame(context), 1.0));
    CHECK(state_of(context, first) == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(state_of(context, second) == RKAU_INSTANCE_STATE_ENDED);
}

TEST_CASE("changed 3D settings reach the instances that play") {
    MixContext context;
    context.host.files.add("one.wav", constant_wav(1.0, 4800));
    REQUIRE(context.load_events(one_event("spatial = { attenuation = [[0, -6]] }\n")) == RKAU_OK);
    REQUIRE(context.play("one") != 0);
    const double before = level_after_frame(context);
    REQUIRE(change_file(context, "events.toml",
                        one_event("spatial = { attenuation = [[0, -20]] }\n")) == RKAU_OK);
    CHECK(near(level_after_frame(context), before * gain_of(-14.0)));
    // An event that is not 3D any more: the instance keeps its place.
    REQUIRE(change_file(context, "events.toml", one_event("")) == RKAU_OK);
    CHECK(near(level_after_frame(context), before * gain_of(-14.0)));
    const rkau_instance flat = context.play("one");
    CHECK(near(level_after_frame(context), (before * gain_of(-14.0)) + 1.0));
    // The other way, the 2D instance stays 2D.
    REQUIRE(change_file(context, "events.toml",
                        one_event("spatial = { attenuation = [[0, -6]] }\n")) == RKAU_OK);
    CHECK(near(level_after_frame(context), before + 1.0));
    CHECK(state_of(context, flat) == RKAU_INSTANCE_STATE_PLAYING);
}

TEST_CASE("a sequence goes on after a reload with the same sounds") {
    MixContext context;
    context.host.files.add("one.wav", constant_wav(1.0, 480));
    context.host.files.add("half.wav", constant_wav(0.5, 480));
    const auto event = [](std::string_view keys) {
        return "[events.steps]\nsounds = ['one.wav', 'half.wav']\npick = 'sequence'\n" +
               std::string(keys);
    };
    REQUIRE(context.load_events(event("")) == RKAU_OK);
    REQUIRE(context.play("steps") != 0);
    CHECK(near(level_after_frame(context), 1.0));
    REQUIRE(change_file(context, "events.toml", event("volume_db = -20\n")) == RKAU_OK);
    REQUIRE(context.play("steps") != 0);
    CHECK(near(level_after_frame(context), 0.05));
}

TEST_CASE("a broken event file changes nothing and gives the place of the error") {
    Playing playing("volume_db = -6\n");
    REQUIRE(playing.change("volume_db = 'loud'\n") == RKAU_ERROR_INVALID_FILE);
    CHECK(playing.context.host.diagnostics.text() ==
          "error events.toml:4:13 'volume_db' must be a number or a list of two numbers\n");
    CHECK(near(level_after_frame(playing.context), gain_of(-6.0)));
    CHECK(find_event(playing.context, "one") != 0);

    // A file that is gone.
    playing.context.host.files.remove("events.toml");
    CHECK(file_changed(playing.context, "events.toml") == RKAU_ERROR_FILE_READ);
    CHECK(near(level_after_frame(playing.context), gain_of(-6.0)));

    // The next good file applies.
    REQUIRE(playing.change("volume_db = -20\n") == RKAU_OK);
    CHECK(near(level_after_frame(playing.context), gain_of(-20.0)));
}

TEST_CASE("an event that is gone plays no new sound and keeps its id") {
    Playing playing("volume_db = -6\n");
    const MixContext& context = playing.context;
    const rkau_event_id event = find_event(context, "one");
    REQUIRE(change_file(playing.context, "events.toml", "[events.two]\nsounds = ['one.wav']\n") ==
            RKAU_OK);
    CHECK(find_event(context, "one") == 0);
    CHECK(find_event(context, "two") != 0);
    // The instance plays on.
    CHECK(near(level_after_frame(context), gain_of(-6.0)));
    rkau_instance silent = 0;
    CHECK(rkau_event_play(context.get(), event, &silent) == RKAU_OK);
    CHECK(near(level_after_frame(context), gain_of(-6.0)));
    CHECK(state_of(context, silent) == RKAU_INSTANCE_STATE_ENDED);

    // The name is back: the old id and the old instance work again.
    REQUIRE(playing.change("volume_db = -20\n") == RKAU_OK);
    CHECK(find_event(context, "one") == event);
    CHECK(find_event(context, "two") == 0);
    CHECK(near(level_after_frame(context), gain_of(-20.0)));
    CHECK(rkau_event_play(context.get(), event, nullptr) == RKAU_OK);
    CHECK(near(level_after_frame(context), 2.0 * gain_of(-20.0)));
}

TEST_CASE("a play of an event that is gone stops no instance of it") {
    Playing playing("max_instances = 1\nat_limit = 'stop_oldest'\n");
    const MixContext& context = playing.context;
    const rkau_event_id event = find_event(context, "one");
    CHECK(near(level_after_frame(context), 1.0));
    REQUIRE(change_file(playing.context, "events.toml", "") == RKAU_OK);
    CHECK(rkau_event_play(context.get(), event, nullptr) == RKAU_OK);
    static_cast<void>(level_after_frame(context));
    CHECK(near(level_after_frame(context), 1.0));
}

TEST_CASE("an event that is back in a new file gives its instances its values") {
    Playing playing("");
    MixContext& context = playing.context;
    REQUIRE(change_file(context, "events.toml", "") == RKAU_OK);
    CHECK(near(level_after_frame(context), 1.0));
    REQUIRE(context.load_events(one_event("params.speed = { range = [0, 10], default = 10 }\n"
                                          "[[events.one.curves]]\nparam = 'speed'\n"
                                          "target = 'volume_db'\npoints = [[0, -20], [10, 0]]\n"),
                                "more.toml") == RKAU_OK);
    REQUIRE(rkau_instance_set_param(context.get(), playing.instance, find_param(context, "speed"),
                                    0.0F) == RKAU_OK);
    static_cast<void>(level_after_frame(context));
    CHECK(near(level_after_frame(context), 0.1));
}

TEST_CASE("an event can move to another file") {
    Playing playing("");
    MixContext& context = playing.context;
    const rkau_event_id event = find_event(context, "one");
    REQUIRE(context.load_events("[events.other]\nsounds = ['one.wav']\n", "more.toml") == RKAU_OK);
    // The name is still in the first file.
    CHECK(change_file(context, "more.toml", one_event("volume_db = -6\n")) ==
          RKAU_ERROR_INVALID_FILE);
    CHECK(context.host.diagnostics.text() ==
          "error more.toml:1:9 the event 'one' is in another event file\n");
    CHECK(find_event(context, "other") != 0);
    REQUIRE(change_file(context, "events.toml", "") == RKAU_OK);
    REQUIRE(file_changed(context, "more.toml") == RKAU_OK);
    CHECK(find_event(context, "one") == event);
    CHECK(near(level_after_frame(context), gain_of(-6.0)));
}

TEST_CASE("a parameter can change its kind when no other event has it") {
    MixContext context;
    constexpr std::string_view number =
        "[events.a]\nsounds = ['tone.wav']\nparams.surface = { range = [0, 1] }\n";
    constexpr std::string_view named =
        "[events.a]\nsounds = ['tone.wav']\nparams.surface = { values = ['grass'] }\n";
    REQUIRE(context.load_events(number) == RKAU_OK);
    const rkau_param_id surface = find_param(context, "surface");
    REQUIRE(change_file(context, "events.toml", named) == RKAU_OK);
    CHECK(find_param(context, "surface") == surface);

    // With the parameter in another file, it is an error as at a load, and
    // the kind stays.
    REQUIRE(context.load_events(
                "[events.b]\nsounds = ['tone.wav']\nparams.surface = { values = ['snow'] }\n",
                "more.toml") == RKAU_OK);
    CHECK(change_file(context, "events.toml", number) == RKAU_ERROR_INVALID_FILE);
    CHECK(context.host.diagnostics.text().starts_with("error events.toml:3:8 "));
    context.host.files.add(
        "last.toml", "[events.c]\nsounds = ['tone.wav']\nparams.surface = { values = ['ice'] }\n");
    CHECK(rkau_event_file_load(context.get(), "last.toml", 9) == RKAU_OK);
}

TEST_CASE("a broken event file keeps the kinds of its parameters") {
    MixContext context;
    REQUIRE(context.load_events("[events.a]\nsounds = ['tone.wav']\n"
                                "params.surface = { range = [0, 1] }\n") == RKAU_OK);
    REQUIRE(context.load_events("[events.b]\nsounds = ['tone.wav']\n"
                                "params.speed = { range = [0, 1] }\n",
                                "more.toml") == RKAU_OK);
    // The first parameter could change its kind, but the second one cannot.
    CHECK(change_file(context, "events.toml",
                      "[events.a]\nsounds = ['tone.wav']\n"
                      "params.surface = { values = ['grass'] }\n"
                      "params.speed = { values = ['slow'] }\n") == RKAU_ERROR_INVALID_FILE);
    CHECK(context.load_events("[events.c]\nsounds = ['tone.wav']\n"
                              "params.surface = { range = [0, 1] }\n",
                              "last.toml") == RKAU_OK);
}

TEST_CASE("a filter that is gone during a pause is gone after it") {
    MixContext context;
    context.host.files.add("one.wav", constant_wav(1.0, 4800));
    REQUIRE(context.load_mix("[bus.sfx]\n") == RKAU_OK);
    const std::string params = "bus = 'sfx'\nparams.open = { range = [0, 1] }\n";
    // 10 Hz is the lowest cutoff.
    REQUIRE(context.load_events(one_event(params + "[[events.one.curves]]\nparam = 'open'\n"
                                                   "target = 'low_pass_hz'\n"
                                                   "points = [[0, 10], [1, 10]]\n")) == RKAU_OK);
    REQUIRE(context.play("one") != 0);
    static_cast<void>(level_after_frame(context));
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("sfx"), 1) == RKAU_OK);
    context.update();
    context.skip(4800);
    context.update();
    REQUIRE(change_file(context, "events.toml", one_event(params)) == RKAU_OK);
    context.update();
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("sfx"), 0) == RKAU_OK);
    static_cast<void>(level_after_frame(context));
    CHECK(near(level_after_frame(context), 1.0));
}

TEST_CASE("the game finds only the parameters and values that the event files have") {
    MixContext context;
    const auto event = [](std::string_view params) {
        return "[events.a]\nsounds = ['tone.wav']\n" + std::string(params);
    };
    const std::string both = event("params.speed = { range = [0, 1] }\n"
                                   "params.surface = { values = ['grass', 'snow'] }\n");
    REQUIRE(context.load_events(both) == RKAU_OK);
    const rkau_param_id speed = find_param(context, "speed");
    const rkau_param_id surface = find_param(context, "surface");
    const auto find_value = [&](std::string_view name) {
        std::uint32_t value = 0;
        rkau_param_find_value(context.get(), surface, name.data(), name.size(), &value);
        return value;
    };
    const std::uint32_t snow = find_value("snow");
    CHECK(snow != 0);
    REQUIRE(change_file(context, "events.toml",
                        event("params.surface = { values = ['grass'] }\n")) == RKAU_OK);
    CHECK(find_param(context, "speed") == 0);
    CHECK(find_param(context, "surface") == surface);
    CHECK(find_value("snow") == 0);
    CHECK(find_value("grass") != 0);
    // The names are back with the same ids.
    REQUIRE(change_file(context, "events.toml", both) == RKAU_OK);
    CHECK(find_param(context, "speed") == speed);
    CHECK(find_value("snow") == snow);
}

TEST_CASE("the sound set that the game chose and its sequence go on after a reload") {
    MixContext context;
    context.host.files.add("one.wav", constant_wav(1.0, 480));
    context.host.files.add("half.wav", constant_wav(0.5, 480));
    const auto event = [](std::string_view values) {
        return "[events.one]\npick = 'sequence'\nparams.surface = { values = " +
               std::string(values) +
               ", default = 'grass' }\n"
               "sound_sets = { param = 'surface', grass = ['tone.wav'], "
               "snow = ['one.wav', 'half.wav'] }\n";
    };
    REQUIRE(context.load_events(event("['grass', 'snow']")) == RKAU_OK);
    const rkau_param_id surface = find_param(context, "surface");
    std::uint32_t snow = 0;
    REQUIRE(rkau_param_find_value(context.get(), surface, "snow", 4, &snow) == RKAU_OK);
    REQUIRE(rkau_event_set_param(context.get(), find_event(context, "one"), surface,
                                 static_cast<float>(snow)) == RKAU_OK);
    REQUIRE(context.play("one") != 0);
    CHECK(near(level_after_frame(context), 1.0));
    REQUIRE(change_file(context, "events.toml", event("['snow', 'grass']")) == RKAU_OK);
    REQUIRE(context.play("one") != 0);
    CHECK(near(level_after_frame(context), 0.5));
}

TEST_CASE("a path that is not a file of the context does nothing") {
    MixContext context;
    CHECK(file_changed(context, "events.toml") == RKAU_OK);
    REQUIRE(context.load_events("[events.tone]\nsounds = ['tone.wav']\n") == RKAU_OK);
    const std::size_t allocations = context.host.allocator.total_allocations();
    CHECK(file_changed(context, "other.toml") == RKAU_OK);
    CHECK(file_changed(context, "") == RKAU_OK);
    CHECK(rkau_file_changed(context.get(), nullptr, 0) == RKAU_OK);
    CHECK(context.host.allocator.total_allocations() == allocations);
    CHECK(context.host.files.loads("other.toml") == 0);
    CHECK(rkau_file_changed(nullptr, "a", 1) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_file_changed(context.get(), nullptr, 1) == RKAU_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("a callback of a load cannot reload a file") {
    struct State {
        rkau_context* context = nullptr;
        rkau_result result = RKAU_OK;
        int calls = 0;
    } state;
    rakit::test::TestHost host;
    host.files.add("events.toml", "[events.a]\nsounds = ['gone.wav']\n");
    rkau_context_desc desc = host.context_desc();
    desc.diagnostics.user_data = &state;
    desc.diagnostics.report = [](void* user_data, const rkau_diagnostic*) {
        auto* self = static_cast<State*>(user_data);
        self->result = rkau_file_changed(self->context, "events.toml", 11);
        ++self->calls;
    };
    const rakit::test::TestContext context(desc);
    state.context = context.get();
    REQUIRE(rkau_event_file_load(context.get(), "events.toml", 11) == RKAU_OK);
    CHECK(state.calls == 1);
    CHECK(state.result == RKAU_ERROR_INVALID_ARGUMENT);
    REQUIRE(rkau_file_changed(context.get(), "events.toml", 11) == RKAU_OK);
    CHECK(state.calls == 2);
    CHECK(state.result == RKAU_ERROR_INVALID_ARGUMENT);
}

namespace {

// Reloads the event "one" with new parameters, curves and sounds, with
// `count` allocations that work. Gives true when that was enough.
bool reload_with_allocations(std::size_t count) {
    constexpr std::string_view before =
        "params.speed = { range = [0, 10], default = 5 }\n"
        "[[events.one.curves]]\nparam = 'speed'\ntarget = 'volume_db'\n"
        "points = [[0, -20], [10, 0]]\n";
    constexpr std::string_view after = "volume_db = -6\nparams.size = { range = [0, 1] }\n"
                                       "params.surface = { values = ['grass', 'snow'] }\n"
                                       "sound_sets = { param = 'surface', snow = ['tone.wav'] }\n"
                                       "[events.two]\nsounds = ['high.wav', 'half.wav']\n";
    Playing playing(before);
    MixContext& context = playing.context;
    context.host.files.add("half.wav", constant_wav(0.5, 4800));
    context.host.allocator.fail_after(count);
    const rkau_result result = playing.change(after);
    context.host.allocator.fail_after(100000);
    if (result != RKAU_OK) {
        CHECK(result == RKAU_ERROR_OUT_OF_MEMORY);
        CHECK(find_event(context, "two") == 0);
        CHECK(find_param(context, "surface") == 0);
        CHECK(near(level_after_frame(context), gain_of(-10.0)));
        // The same file loads when there is memory again.
        CHECK(playing.change(after) == RKAU_OK);
    }
    CHECK(near(level_after_frame(context), gain_of(-6.0)));
    CHECK(context.host.diagnostics.text().empty());
    CHECK(context.host.files.live_files() == 0);
    return result == RKAU_OK;
}

} // namespace

TEST_CASE("an event reload that gets no memory changes nothing") {
    std::size_t count = 0;
    while (count < 1000 && !reload_with_allocations(count)) {
        ++count;
    }
    CHECK(count > 10);
    CHECK(count < 1000);
}

TEST_CASE("the renders and updates after an event reload do not allocate") {
    Playing playing("volume_db = -6\n");
    REQUIRE(playing.change("volume_db = -20\n") == RKAU_OK);
    const std::size_t allocations = playing.context.host.allocator.total_allocations();
    const std::size_t new_calls = rakit::test::global_new_calls();
    std::vector<float> samples(2 * game_frame);
    const std::size_t own_calls = rakit::test::global_new_calls() - new_calls;
    for (int frame = 0; frame < 4; ++frame) {
        REQUIRE(rkau_context_update(playing.context.get(), 0.01F) == RKAU_OK);
        rkau_context_render(playing.context.get(), samples.data(), game_frame);
    }
    CHECK(playing.context.host.allocator.total_allocations() == allocations);
    CHECK(rakit::test::global_new_calls() - new_calls == own_calls);
}
