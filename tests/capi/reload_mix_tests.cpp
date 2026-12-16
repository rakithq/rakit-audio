// Tests of rkau_file_changed for the mix file through the C API.
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "reload_support.hpp"
#include "tone_measure.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::amplitude_at;
using rakit::test::bus_ramp_frames;
using rakit::test::butterworth_gain;
using rakit::test::change_file;
using rakit::test::constant_wav;
using rakit::test::count_differences;
using rakit::test::file_changed;
using rakit::test::FilterShape;
using rakit::test::gain_of;
using rakit::test::game_frame;
using rakit::test::largest_step;
using rakit::test::level_after_frame;
using rakit::test::MixContext;
using rakit::test::near;

namespace {

rkau_snapshot_id find_snapshot(const MixContext& context, std::string_view name) {
    rkau_snapshot_id snapshot = 0;
    rkau_snapshot_find(context.get(), name.data(), name.size(), &snapshot);
    return snapshot;
}

// The events of the tests: loops of the value 1 ("one") and of the 1 kHz tone
// ("tone") on the bus "sfx", a short 1 kHz tone there ("short"), and a loop of
// the value 0 on the bus "voice".
constexpr std::string_view event_file = "[events.one]\nsounds = ['one.wav']\nloop = true\n"
                                        "bus = 'sfx'\n"
                                        "[events.tone]\nsounds = ['tone.wav']\nloop = true\n"
                                        "bus = 'sfx'\n"
                                        "[events.short]\nsounds = ['short.wav']\nbus = 'sfx'\n"
                                        "[events.quiet]\nsounds = ['zero.wav']\nloop = true\n"
                                        "bus = 'voice'\n";

// A context with the mix `mix` and the events above.
struct Mixed {
    explicit Mixed(std::string_view mix, std::uint32_t max_commands = 0)
        : context(2, max_commands) {
        context.host.files.add("one.wav", constant_wav(1.0, 4800));
        context.host.files.add("zero.wav", constant_wav(0.0, 4800));
        context.host.files.add("short.wav", rakit::test::tone_wav(1000.0, 0.5, 2400));
        REQUIRE(context.load_mix(mix) == RKAU_OK);
        REQUIRE(context.load_events(event_file) == RKAU_OK);
    }
    [[nodiscard]] rkau_result change(std::string_view mix) {
        return change_file(context, "mix.toml", mix);
    }
    // Plays `event` and gives the level after two game frames.
    double start(std::string_view event) const {
        CHECK(context.play(event) != 0);
        static_cast<void>(level_after_frame(context));
        return level_after_frame(context);
    }
    // The level when the change of a reload is over, also one that fades the
    // output.
    [[nodiscard]] double settled_level() const {
        static_cast<void>(level_after_frame(context));
        static_cast<void>(level_after_frame(context));
        return level_after_frame(context);
    }

    MixContext context;
};

} // namespace

TEST_CASE("a changed bus volume ramps over 5 ms for the sounds that play") {
    Mixed mixed("[bus.sfx]\nvolume_db = 0\n[bus.voice]\n");
    CHECK(near(mixed.start("one"), 1.0));
    REQUIRE(mixed.change("[bus.sfx]\nvolume_db = -20\n[bus.voice]\n") == RKAU_OK);
    // The player hears it from the next update on.
    CHECK(near(static_cast<double>(mixed.context.render_left(480).back()), 1.0));
    mixed.context.update();
    const std::vector<float> samples = mixed.context.render_left(480);
    std::size_t wrong = 0;
    for (std::size_t frame = 0; frame < samples.size(); ++frame) {
        const double part =
            std::min(static_cast<double>(frame + 1) / static_cast<double>(bus_ramp_frames), 1.0);
        wrong += near(static_cast<double>(samples[frame]), 1.0 - (0.9 * part)) ? 0U : 1U;
    }
    CHECK(wrong == 0);
    CHECK(mixed.context.host.diagnostics.text().empty());
}

TEST_CASE("a changed filter of the mix changes the sound that plays") {
    Mixed mixed("[bus.sfx]\nlow_pass_hz = 4000\n[bus.voice]\n");
    static_cast<void>(mixed.start("tone"));
    mixed.context.skip(4800);
    const auto amplitude = [&] { return amplitude_at(mixed.context.render_left(4800), 1000.0, 0); };
    const auto expected = [](FilterShape shape, double cutoff_hz) {
        return 0.5 * butterworth_gain(shape, 1000.0, cutoff_hz, 48000.0);
    };
    CHECK(std::abs(amplitude() - expected(FilterShape::low_pass, 4000.0)) < 1e-3);

    const auto change = [&](std::string_view keys) {
        REQUIRE(mixed.change("[bus.sfx]\n" + std::string(keys) + "[bus.voice]\n") == RKAU_OK);
        mixed.context.update();
        // A step of the tone itself is 0.5 * 2 pi * 1000 / 48000.
        CHECK(largest_step(mixed.context.render_left(4800)) < 0.07F);
    };
    change("low_pass_hz = 500\n");
    CHECK(std::abs(amplitude() - expected(FilterShape::low_pass, 500.0)) < 1e-3);
    // Another filter in place of it.
    change("high_pass_hz = 2000\n");
    CHECK(std::abs(amplitude() - expected(FilterShape::high_pass, 2000.0)) < 1e-3);
    change("");
    CHECK(std::abs(amplitude() - 0.5) < 1e-3);
}

namespace {

// A mix in which each part of the mix file has a state: filters, a reverb,
// sends, ducking, snapshots and the limiter.
constexpr std::string_view full_mix =
    "[bus.master]\nlimiter = { ceiling_db = -6, release_ms = 50 }\n"
    "[bus.sfx]\nvolume_db = -3\nlow_pass_hz = 3000\nsends = { room = -6 }\n"
    "[bus.voice]\nhigh_pass_hz = 100\n"
    "[bus.room]\nreverb = { decay_seconds = 1.5, room_size = 0.5 }\n"
    "[[ducking]]\nwhen = 'voice'\ntarget = 'sfx'\namount_db = 12\nattack_ms = 80\n"
    "[snapshot.low]\nfade_ms = 120\n[snapshot.low.bus.sfx]\nlow_pass_hz = 400\n"
    "volume_db = -9\n[snapshot.low.bus.room]\nreverb = { decay_seconds = 3 }\n";

// Plays `full_mix` with moves in each part, and calls `between` before each
// update.
template <class Between> std::vector<float> play_full_mix(Mixed& mixed, const Between& between) {
    std::vector<float> all;
    CHECK(mixed.context.play("tone") != 0);
    for (int frame = 0; frame < 40; ++frame) {
        if (frame == 4) {
            CHECK(mixed.context.play("quiet") != 0);
        }
        if (frame == 8) {
            CHECK(rkau_snapshot_set_active(mixed.context.get(), find_snapshot(mixed.context, "low"),
                                           1) == RKAU_OK);
        }
        between(frame);
        mixed.context.update(0.01F);
        const std::vector<float> samples = mixed.context.render(game_frame);
        all.insert(all.end(), samples.begin(), samples.end());
    }
    return all;
}

} // namespace

TEST_CASE("a mix file with no change in it changes no sample of the output") {
    Mixed plain(full_mix);
    Mixed reloaded(full_mix);
    const std::vector<float> expected = play_full_mix(plain, [](int) {});
    const std::vector<float> samples = play_full_mix(reloaded, [&](int frame) {
        // Also two reloads between two updates.
        for (int count = 0; count < frame % 3; ++count) {
            REQUIRE(file_changed(reloaded.context, "mix.toml") == RKAU_OK);
        }
    });
    CHECK(count_differences(samples, expected, 0.0F) == 0);
    CHECK(reloaded.context.host.diagnostics.text().empty());
}

TEST_CASE("a new bus order changes no sample of the output") {
    constexpr std::string_view first = "[bus.sfx]\nvolume_db = -6\nparent = 'group'\n"
                                       "sends = { room = -6 }\n"
                                       "[bus.voice]\n[bus.group]\nlow_pass_hz = 500\n"
                                       "[bus.room]\nvolume_db = -3\n";
    constexpr std::string_view second = "[bus.new]\n[bus.room]\nvolume_db = -3\n"
                                        "[bus.group]\nlow_pass_hz = 500\n"
                                        "[bus.more]\nparent = 'group'\n[bus.voice]\n"
                                        "[bus.sfx]\nvolume_db = -6\nparent = 'group'\n"
                                        "sends = { room = -6 }\n";
    Mixed plain(first);
    Mixed changed(first);
    const auto play = [](Mixed& mixed, std::string_view mix) {
        std::vector<float> all;
        CHECK(mixed.context.play("tone") != 0);
        CHECK(rkau_bus_set_paused(mixed.context.get(), mixed.context.bus("voice"), 1) == RKAU_OK);
        for (int frame = 0; frame < 10; ++frame) {
            if (frame == 5) {
                CHECK(mixed.change(mix) == RKAU_OK);
                CHECK(mixed.context.play("tone") != 0);
            }
            mixed.context.update(0.01F);
            const std::vector<float> samples = mixed.context.render(game_frame);
            all.insert(all.end(), samples.begin(), samples.end());
        }
        return all;
    };
    const std::vector<float> expected = play(plain, first);
    CHECK(count_differences(play(changed, second), expected, 1e-6F) == 0);
    CHECK(changed.context.bus("new") != 0);
}

TEST_CASE("a new way through the buses fades the output out and in") {
    Mixed mixed("[bus.sfx]\n[bus.voice]\n[bus.group]\nvolume_db = -20\n");
    CHECK(near(mixed.start("one"), 1.0));
    const auto change = [&](std::string_view mix, double level) {
        REQUIRE(mixed.change(mix) == RKAU_OK);
        mixed.context.update();
        const std::vector<float> samples = mixed.context.render_left(960);
        // A straight ramp of 5 ms, with no larger step.
        CHECK(largest_step(samples) < 1.2F / 240.0F);
        CHECK(std::ranges::min(samples) < 0.01F);
        CHECK(near(mixed.settled_level(), level));
    };
    // Another parent.
    change("[bus.sfx]\nparent = 'group'\n[bus.voice]\n[bus.group]\nvolume_db = -20\n", 0.1);
    change("[bus.sfx]\n[bus.voice]\n[bus.group]\nvolume_db = -20\n", 1.0);
    // A bus that is gone.
    change("[bus.sfx]\n[bus.voice]\n", 1.0);
    // A limiter that comes and goes.
    change("[bus.master]\nlimiter = { ceiling_db = -20 }\n[bus.sfx]\n[bus.voice]\n", 0.1);
    change("[bus.sfx]\n[bus.voice]\n", 1.0);
    CHECK(mixed.context.host.diagnostics.text().empty());
}

TEST_CASE("a changed level of a send ramps, and a new send comes in with a ramp") {
    const auto mix = [](std::string_view sends) {
        return "[bus.sfx]\nvolume_db = -20\nsends = {" + std::string(sends) +
               "}\n[bus.voice]\n[bus.aux]\n[bus.other]\n";
    };
    Mixed mixed(mix("aux = -20"));
    // The bus gives 0.1 to its parent and 0.01 to the send.
    CHECK(near(mixed.start("one"), 0.11));
    REQUIRE(mixed.change(mix("aux = 0")) == RKAU_OK);
    mixed.context.update();
    const std::vector<float> samples = mixed.context.render_left(480);
    CHECK(largest_step(samples) < 0.1F / 200.0F);
    CHECK(near(static_cast<double>(samples[119]), 0.155));
    CHECK(near(static_cast<double>(samples.back()), 0.2));

    REQUIRE(mixed.change(mix("aux = 0, other = 0")) == RKAU_OK);
    mixed.context.update();
    const std::vector<float> added = mixed.context.render_left(480);
    CHECK(largest_step(added) < 0.1F / 200.0F);
    CHECK(std::ranges::min(added) > 0.19F);
    CHECK(near(static_cast<double>(added.back()), 0.3));

    // A send that is gone.
    REQUIRE(mixed.change(mix("other = 0")) == RKAU_OK);
    CHECK(near(mixed.settled_level(), 0.2));
}

TEST_CASE("a changed decay time keeps the echoes, and a new room starts them again") {
    const auto mix = [](std::string_view reverb) {
        return "[bus.sfx]\nreverb = {" + std::string(reverb) + "}\n[bus.voice]\n";
    };
    const auto level = [](const std::vector<float>& samples) {
        double sum = 0.0;
        for (const float sample : samples) {
            sum += static_cast<double>(sample) * static_cast<double>(sample);
        }
        return std::sqrt(sum / static_cast<double>(samples.size()));
    };
    Mixed mixed(mix("decay_seconds = 3"));
    const MixContext& context = mixed.context;
    REQUIRE(context.play("short") != 0);
    context.update();
    context.skip(9600);
    const double before = level(context.render_left(2400));
    CHECK(before > 0.005);

    // The tail goes on from its level and falls by 60 dB in 0.3 seconds.
    REQUIRE(mixed.change(mix("decay_seconds = 0.3")) == RKAU_OK);
    context.update();
    const double after = level(context.render_left(1200));
    CHECK(after > 0.5 * before);
    context.skip(13200);
    const double end = level(context.render_left(2400));
    CHECK(end < before * 0.004);
    CHECK(end > 0.0);

    REQUIRE(mixed.change(mix("decay_seconds = 3")) == RKAU_OK);
    REQUIRE(context.play("short") != 0);
    context.update();
    context.skip(9600);
    CHECK(level(context.render_left(2400)) > 0.005);
    REQUIRE(mixed.change(mix("decay_seconds = 3, room_size = 0.2")) == RKAU_OK);
    context.update();
    context.skip(960);
    CHECK(level(context.render_left(2400)) == 0.0);
}

TEST_CASE("a new room of a reverb does not click") {
    const auto mix = [](std::string_view reverb) {
        return "[bus.sfx]\n" + std::string(reverb) + "[bus.voice]\n";
    };
    Mixed mixed(mix("reverb = { decay_seconds = 0.3 }\n"));
    const MixContext& context = mixed.context;
    REQUIRE(context.play("one") != 0);
    context.update();
    context.skip(48000);
    const double level = level_after_frame(context);
    CHECK(level > 0.05);
    for (const std::string_view reverb : {
             "reverb = { decay_seconds = 0.3, room_size = 0.8 }\n",
             "reverb = { decay_seconds = 0.3, room_size = 0.8, pre_delay_ms = 20 }\n",
             "",
             "reverb = { decay_seconds = 0.3 }\n",
         }) {
        REQUIRE(mixed.change(mix(reverb)) == RKAU_OK);
        context.update();
        // The fades of the output move by at most 1 / 240 for each frame.
        CHECK(largest_step(context.render_left(48000)) < 0.006F);
    }
}

TEST_CASE("the sounds of a bus that is gone play on the master bus until it is back") {
    constexpr std::string_view whole = "[bus.sfx]\nvolume_db = -20\n[bus.voice]\n";
    Mixed mixed(whole);
    const MixContext& context = mixed.context;
    CHECK(near(mixed.start("one"), 0.1));
    const rkau_bus_id sfx = context.bus("sfx");
    REQUIRE(mixed.change("[bus.voice]\n") == RKAU_OK);
    CHECK(context.host.diagnostics.text() ==
          "warning events.toml:4:7 the bus 'sfx' of the event 'one' is not in the mix; the event "
          "plays on the master bus\n"
          "warning events.toml:8:7 the bus 'sfx' of the event 'tone' is not in the mix; the event "
          "plays on the master bus\n"
          "warning events.toml:11:7 the bus 'sfx' of the event 'short' is not in the mix; the "
          "event plays on the master bus\n");
    CHECK(context.bus("sfx") == 0);
    CHECK(near(mixed.settled_level(), 1.0));

    // The id stays valid, and a pause counts again when the bus is back.
    REQUIRE(rkau_bus_set_paused(context.get(), sfx, 1) == RKAU_OK);
    CHECK(near(mixed.settled_level(), 1.0));
    REQUIRE(mixed.change(whole) == RKAU_OK);
    CHECK(context.bus("sfx") == sfx);
    CHECK(near(mixed.settled_level(), 0.0));
    REQUIRE(rkau_bus_set_paused(context.get(), sfx, 0) == RKAU_OK);
    CHECK(near(mixed.settled_level(), 0.1));
}

TEST_CASE("a paused bus stays paused over a reload and its sounds keep their position") {
    MixContext context;
    REQUIRE(context.load_mix("[bus.sfx]\n") == RKAU_OK);
    REQUIRE(context.load_events("[events.ramp]\nsounds = ['ramp.wav']\nbus = 'sfx'\n") == RKAU_OK);
    REQUIRE(context.play("ramp") != 0);
    context.update();
    context.skip(1000);
    const rkau_bus_id sfx = context.bus("sfx");
    REQUIRE(rkau_bus_set_paused(context.get(), sfx, 1) == RKAU_OK);
    context.update();
    context.skip(1000);
    REQUIRE(change_file(context, "mix.toml", "[bus.first]\n[bus.sfx]\nvolume_db = -20\n") ==
            RKAU_OK);
    context.update();
    const std::vector<float> silence = context.render_left(1000);
    CHECK(std::ranges::max(silence) == 0.0F);
    REQUIRE(rkau_bus_set_paused(context.get(), sfx, 0) == RKAU_OK);
    context.update();
    const std::vector<float> samples = context.render_left(480);
    // 1000 frames and the 240 frames of the ramp out came before.
    CHECK(near(static_cast<double>(samples.back()),
               0.1 * static_cast<double>(rakit::test::ramp_at(1240 + 479))));
}

TEST_CASE("an active snapshot goes on with its changed values") {
    const auto mix = [](std::string_view snapshot) {
        return "[bus.sfx]\n[bus.voice]\n" + std::string(snapshot);
    };
    Mixed mixed(mix("[snapshot.low]\nfade_ms = 0\nbus.sfx.volume_db = -20\n"));
    const MixContext& context = mixed.context;
    const rkau_snapshot_id low = find_snapshot(context, "low");
    static_cast<void>(mixed.start("one"));
    REQUIRE(rkau_snapshot_set_active(context.get(), low, 1) == RKAU_OK);
    CHECK(near(mixed.settled_level(), 0.1));
    REQUIRE(mixed.change(mix("[snapshot.other]\nbus.sfx.volume_db = 6\n[snapshot.low]\n"
                             "fade_ms = 0\nbus.sfx.volume_db = -6\n")) == RKAU_OK);
    CHECK(near(mixed.settled_level(), gain_of(-6.0)));
    CHECK(find_snapshot(context, "low") == low);
}

TEST_CASE("an active snapshot that a changed mix removes is on again when it is back") {
    const auto mix = [](std::string_view snapshot) {
        return "[bus.sfx]\n[bus.voice]\n" + std::string(snapshot);
    };
    Mixed mixed(mix("[snapshot.low]\nfade_ms = 0\nbus.sfx.volume_db = -20\n"));
    const MixContext& context = mixed.context;
    const rkau_snapshot_id low = find_snapshot(context, "low");
    static_cast<void>(mixed.start("one"));
    REQUIRE(rkau_snapshot_set_active(context.get(), low, 1) == RKAU_OK);
    CHECK(near(mixed.settled_level(), 0.1));
    // Without the snapshot, the value of the mix file applies.
    REQUIRE(mixed.change(mix("")) == RKAU_OK);
    CHECK(find_snapshot(context, "low") == 0);
    CHECK(near(mixed.settled_level(), 1.0));
    // It comes back with its fade.
    REQUIRE(mixed.change(mix("[snapshot.low]\nfade_ms = 100\nbus.sfx.volume_db = -20\n")) ==
            RKAU_OK);
    CHECK(level_after_frame(context) > 0.8);
    for (int frame = 0; frame < 12; ++frame) {
        static_cast<void>(level_after_frame(context));
    }
    CHECK(near(level_after_frame(context), 0.1));
    // The game can turn it off while it is gone.
    REQUIRE(mixed.change(mix("")) == RKAU_OK);
    REQUIRE(rkau_snapshot_set_active(context.get(), low, 0) == RKAU_OK);
    REQUIRE(mixed.change(mix("[snapshot.low]\nfade_ms = 0\nbus.sfx.volume_db = -20\n")) == RKAU_OK);
    CHECK(near(mixed.settled_level(), 1.0));
}

TEST_CASE("the ducking goes on with its changed amount") {
    const auto mix = [](std::string_view ducking) {
        return "[bus.sfx]\n[bus.voice]\n" + std::string(ducking);
    };
    Mixed mixed(mix("[[ducking]]\nwhen = 'voice'\ntarget = 'sfx'\namount_db = 20\n"
                    "attack_ms = 0\nrelease_ms = 1000\n"));
    static_cast<void>(mixed.start("one"));
    REQUIRE(mixed.context.play("quiet") != 0);
    CHECK(near(mixed.settled_level(), 0.1));
    // The rule stays at its full level, with no new attack.
    REQUIRE(mixed.change(mix("[[ducking]]\nwhen = 'voice'\ntarget = 'sfx'\namount_db = 6\n"
                             "attack_ms = 10000\n")) == RKAU_OK);
    CHECK(near(level_after_frame(mixed.context), gain_of(-6.0)));
    REQUIRE(mixed.change(mix("")) == RKAU_OK);
    CHECK(near(level_after_frame(mixed.context), 1.0));
}

TEST_CASE("two ducking rules between the same buses each go on with their own level") {
    constexpr std::string_view mix = "[bus.sfx]\n[bus.voice]\n"
                                     "[[ducking]]\nwhen = 'voice'\ntarget = 'sfx'\n"
                                     "amount_db = 6\nattack_ms = 0\n"
                                     "[[ducking]]\nwhen = 'voice'\ntarget = 'sfx'\n"
                                     "amount_db = 20\nattack_ms = 10000\n";
    Mixed mixed(mix);
    static_cast<void>(mixed.start("one"));
    REQUIRE(mixed.context.play("quiet") != 0);
    const double before = mixed.settled_level();
    CHECK(before > 0.45);
    REQUIRE(mixed.change(mix) == RKAU_OK);
    CHECK(std::abs(mixed.settled_level() - before) < 0.01);
}

TEST_CASE("a changed ceiling of the limiter applies with no click") {
    const auto mix = [](std::string_view ceiling) {
        return "[bus.master]\nlimiter = { ceiling_db = " + std::string(ceiling) +
               ", release_ms = 10 }\n[bus.sfx]\n[bus.voice]\n";
    };
    Mixed mixed(mix("-6"));
    CHECK(near(mixed.start("one"), gain_of(-6.0)));
    REQUIRE(mixed.change(mix("-20")) == RKAU_OK);
    mixed.context.update();
    const std::vector<float> down = mixed.context.render_left(960);
    CHECK(largest_step(down) < 0.5F / 100.0F);
    CHECK(near(static_cast<double>(down.back()), 0.1));
    REQUIRE(mixed.change(mix("-6")) == RKAU_OK);
    mixed.context.update();
    const std::vector<float> back = mixed.context.render_left(4800);
    CHECK(largest_step(back) < 0.5F / 100.0F);
    CHECK(near(static_cast<double>(back.back()), gain_of(-6.0)));
}

TEST_CASE("an event gets the bus that a changed mix adds") {
    MixContext context;
    context.host.files.add("one.wav", constant_wav(1.0, 4800));
    REQUIRE(context.load_mix("[bus.sfx]\n") == RKAU_OK);
    REQUIRE(context.load_events("[events.one]\nsounds = ['one.wav']\nloop = true\n"
                                "bus = 'late'\n") == RKAU_OK);
    REQUIRE(context.play("one") != 0);
    static_cast<void>(level_after_frame(context));
    CHECK(near(level_after_frame(context), 1.0));
    REQUIRE(change_file(context, "mix.toml", "[bus.sfx]\n[bus.late]\nvolume_db = -20\n") ==
            RKAU_OK);
    context.update();
    const std::vector<float> samples = context.render_left(960);
    CHECK(largest_step(samples) < 1.5F / 240.0F);
    CHECK(near(static_cast<double>(samples.back()), 0.1));
}

TEST_CASE("a broken mix file changes nothing and gives the place of each error") {
    Mixed mixed("[bus.sfx]\nvolume_db = -20\n[bus.voice]\n");
    CHECK(near(mixed.start("one"), 0.1));
    CHECK(mixed.change("[bus.sfx]\nvolume_db = 'loud'\n[bus.new]\nparent = 'gone'\n") ==
          RKAU_ERROR_INVALID_FILE);
    const std::string text = mixed.context.host.diagnostics.text();
    CHECK(text.starts_with("error mix.toml:2:13 "));
    CHECK(text.contains("error mix.toml:4:10 "));
    CHECK(mixed.context.bus("new") == 0);
    CHECK(near(mixed.settled_level(), 0.1));
    mixed.context.host.files.remove("mix.toml");
    CHECK(file_changed(mixed.context, "mix.toml") == RKAU_ERROR_FILE_READ);
    CHECK(near(mixed.settled_level(), 0.1));
    // A second load is still an error.
    CHECK(mixed.context.load_mix("[bus.sfx]\n") == RKAU_ERROR_INVALID_ARGUMENT);
}

namespace {

// Changes `full_mix` to a mix with a new room and new names, with `count`
// allocations that work. Gives true when that was enough.
bool reload_with_allocations(std::size_t count) {
    constexpr std::string_view after =
        "[bus.master]\nlimiter = {}\n[bus.sfx]\nvolume_db = -20\nsends = { hall = -96 }\n"
        "[bus.hall]\nreverb = { room_size = 1 }\n[bus.voice]\n"
        "[[ducking]]\nwhen = 'voice'\ntarget = 'sfx'\namount_db = 6\n"
        "[snapshot.new]\nbus.sfx.volume_db = 0\n";
    Mixed mixed("[bus.sfx]\nvolume_db = -6\n[bus.voice]\n");
    const MixContext& context = mixed.context;
    static_cast<void>(mixed.start("one"));
    mixed.context.host.allocator.fail_after(count);
    const rkau_result result = mixed.change(after);
    mixed.context.host.allocator.fail_after(100000);
    if (result != RKAU_OK) {
        CHECK(result == RKAU_ERROR_OUT_OF_MEMORY);
        CHECK(context.bus("hall") == 0);
        CHECK(find_snapshot(context, "new") == 0);
        CHECK(near(mixed.settled_level(), gain_of(-6.0)));
        CHECK(mixed.change(after) == RKAU_OK);
    }
    CHECK(near(mixed.settled_level(), 0.1));
    CHECK(context.host.diagnostics.text().empty());
    return result == RKAU_OK;
}

} // namespace

TEST_CASE("a mix reload that gets no memory changes nothing") {
    std::size_t count = 0;
    while (count < 1000 && !reload_with_allocations(count)) {
        ++count;
    }
    CHECK(count > 10);
    CHECK(count < 1000);
}

TEST_CASE("the old buses go back to the host when the audio does not use them any more") {
    Mixed mixed(full_mix);
    const MixContext& context = mixed.context;
    static_cast<void>(mixed.settled_level());
    const auto memory = [&] { return context.host.allocator.live_bytes(RKAU_MEMORY_TAG_MIX); };
    REQUIRE(mixed.change(full_mix) == RKAU_OK);
    static_cast<void>(mixed.settled_level());
    const std::size_t once = memory();
    // Updates with no render between them: the audio thread took no graph.
    for (int count = 0; count < 5; ++count) {
        REQUIRE(mixed.change(full_mix) == RKAU_OK);
        context.update();
    }
    CHECK(memory() > once);
    static_cast<void>(mixed.settled_level());
    CHECK(memory() == once);
    // Reloads with no update between them.
    for (int count = 0; count < 5; ++count) {
        REQUIRE(mixed.change(full_mix) == RKAU_OK);
    }
    static_cast<void>(mixed.settled_level());
    CHECK(memory() == once);
}

TEST_CASE("the renders and updates after a mix reload do not allocate") {
    Mixed mixed(full_mix);
    static_cast<void>(mixed.start("one"));
    REQUIRE(mixed.change("[bus.sfx]\nvolume_db = -20\n[bus.voice]\n") == RKAU_OK);
    const std::size_t allocations = mixed.context.host.allocator.total_allocations();
    CHECK(near(mixed.settled_level(), 0.1));
    CHECK(mixed.context.host.allocator.total_allocations() == allocations);
}

TEST_CASE("a mix reload waits for room in the command queue") {
    constexpr std::uint32_t command_count = 4;
    Mixed mixed("[bus.sfx]\n[bus.voice]\n", command_count);
    static_cast<void>(mixed.start("one"));
    // More changes than the queue holds, with no render that empties it.
    for (std::uint32_t count = 0; count < 2 * command_count; ++count) {
        REQUIRE(mixed.change(count % 2 == 0
                                 ? "[bus.voice]\n"
                                 : "[bus.voice]\n[bus.sfx]\nvolume_db = -20\n") == RKAU_OK);
        mixed.context.update();
    }
    for (std::uint32_t count = 0; count < 2 * command_count; ++count) {
        static_cast<void>(level_after_frame(mixed.context));
    }
    CHECK(near(mixed.settled_level(), 0.1));
}

TEST_CASE("a mix file that did not load does nothing when it changes") {
    MixContext context;
    CHECK(change_file(context, "mix.toml", "[bus.sfx]\n") == RKAU_OK);
    CHECK(context.bus("sfx") == 0);
}
