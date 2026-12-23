// Tests of rkau_file_changed for the music of an event file through the C API:
// what changes at once, and what changes at the next start of a section.
#include "golden_audio.hpp"
#include "mix_context.hpp"
#include "music_support.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "reload_support.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using rakit::test::constant_wav;
using rakit::test::fight;
using rakit::test::fight_bar;
using rakit::test::fight_beat;
using rakit::test::fight_length;
using rakit::test::fight_section;
using rakit::test::find_music;
using rakit::test::gain_of;
using rakit::test::load_modes;
using rakit::test::max_difference;
using rakit::test::MusicContext;
using rakit::test::near;
using rakit::test::ramp_from;
using rakit::test::ramp_wav;

namespace {

constexpr float tolerance = 1e-4F;

// The start section of the piece "fight" with the layers `layers`.
std::string calm(std::string_view layers, std::string_view keys = {}) {
    return "[music.fight.sections.calm]\nbars = 2\n" + std::string(keys) + "\nlayers = [" +
           std::string(layers) + "]\n";
}

// A context that plays the section "calm" of the event file `toml` for a time.
// Its sound files are constants, and a ramp that tells the place in the section.
struct Playing {
    explicit Playing(std::string_view toml, std::size_t frames = 480) {
        context.add("one.wav", constant_wav(1.0, fight_length));
        context.add("half.wav", constant_wav(0.5, fight_length));
        context.add("tenth.wav", constant_wav(0.1, fight_length));
        context.add("ramp.wav", ramp_wav(fight_length));
        context.start(toml);
        static_cast<void>(context.render(frames));
    }
    // The new event file, from the next update on.
    void change(std::string_view toml) {
        CHECK(context.change("events.toml", std::string(toml)) == RKAU_OK);
        context.settle();
    }
    // The level after a mixer ramp, 480 frames later.
    [[nodiscard]] float level() { return context.render(480).back(); }

    MusicContext context;
};

constexpr std::string_view danger = "params.danger = { range = [0, 1], default = 0.5 }\n";

// The curve of a layer from `low` dB at the danger 0 to 0 dB at the danger 1.
std::string curve(std::string_view low) {
    return "curves = [{ param = 'danger', target = 'volume_db', points = [[0, " + std::string(low) +
           "], [1, 0]] }]";
}

} // namespace

TEST_CASE("changed volumes and curves reach the layers that play, which stay in their place") {
    for (const std::string_view mode : load_modes) {
        Playing playing(fight(mode, danger) + calm("{ sound = 'ramp.wav' }"), 4800);
        playing.change(fight(mode, std::string(danger) + "volume_db = -3\n") +
                       calm("{ sound = 'ramp.wav', volume_db = -2, " + curve("-8") + " }"));
        static_cast<void>(playing.context.render(480));
        std::vector<float> wanted = ramp_from(4800 + 480, 24000);
        for (float& sample : wanted) {
            sample *= static_cast<float>(gain_of(-3.0 - 2.0 - 4.0));
        }
        CHECK(max_difference(playing.context.render(wanted.size()), wanted) < tolerance);
    }
}

TEST_CASE("a layer keeps its sound file when the changed file has the layers in another order") {
    const std::string piece = fight("decoded");
    Playing playing(piece + calm("{ sound = 'one.wav' }, { sound = 'half.wav' }, "
                                 "{ sound = 'half.wav', volume_db = -96 }"));
    CHECK(near(playing.level(), 1.5));
    playing.change(piece + calm("{ sound = 'half.wav', volume_db = -6 }, "
                                "{ sound = 'one.wav', volume_db = -20 }, "
                                "{ sound = 'half.wav', volume_db = -12 }"));
    CHECK(near(playing.level(), (0.5 * gain_of(-6.0)) + 0.1 + (0.5 * gain_of(-12.0))));
    // The first layer gets another file later, and its other values now. The last
    // layer is gone, and plays on as it was.
    playing.change(piece + calm("{ sound = 'tenth.wav', volume_db = -3 }, { sound = 'one.wav' }"));
    CHECK(near(playing.level(), (0.5 * gain_of(-3.0)) + 1.0 + (0.5 * gain_of(-12.0))));
    // The files change places back.
    playing.change(piece + calm("{ sound = 'one.wav' }, { sound = 'half.wav' }"));
    CHECK(near(playing.level(), 0.5 + 1.0 + (0.5 * gain_of(-12.0))));
    playing.change(piece + calm("{ sound = 'tenth.wav' }, { sound = 'one.wav' }"));
    CHECK(rkau_music_stop(playing.context.get(), 0.0F) == RKAU_OK);
    playing.context.update();
    CHECK(playing.context.play() == RKAU_OK);
    playing.context.settle();
    CHECK(near(playing.level(), 1.1));
}

namespace {

// One event file of a test: a letter for the sound file of each layer, and for
// each layer that plays the index of its layer in this list, or '-' when it is
// gone.
using LayerList = std::pair<std::string_view, std::string_view>;

constexpr double value_of(char file) {
    // 0.1, 0.2 and 0.3.
    return 0.1 * static_cast<double>(file - 'a' + 1);
}

// The volume of the layer `index` in the list number `list`: another one for
// each layer of a test.
double volume_of(std::size_t list, std::size_t index) {
    return -(3.0 * static_cast<double>(list)) - (1.3 * static_cast<double>(index));
}

// The section with the list number `list`, or another section for no files.
std::string with_layers(std::string_view files, std::size_t list) {
    if (files.empty()) {
        return fight("decoded") + fight_section("other", "a.wav");
    }
    std::string layers;
    for (std::size_t index = 0; index < files.size(); ++index) {
        layers += "{ sound = '";
        layers += files[index];
        layers += ".wav', volume_db = ";
        layers += std::to_string(volume_of(list, index));
        layers += " }, ";
    }
    return fight("decoded") + calm(layers);
}

// Plays the first list, loads the other ones, and compares the level after each
// one. The voices play the files of the first list all the time.
void check_lists(const std::vector<LayerList>& lists) {
    MusicContext context;
    for (const char file : {'a', 'b', 'c'}) {
        context.add(std::string(1, file) + ".wav", constant_wav(value_of(file), fight_length));
    }
    context.add("e.wav", constant_wav(0.0, 0));
    context.start(with_layers(lists.front().first, 0));
    static_cast<void>(context.render(480));
    std::vector<double> volumes(lists.front().second.size());
    for (std::size_t list = 0; list < lists.size(); ++list) {
        if (list > 0) {
            CHECK(context.change("events.toml", with_layers(lists[list].first, list)) == RKAU_OK);
            context.settle();
        }
        double level = 0.0;
        for (std::size_t layer = 0; layer < volumes.size(); ++layer) {
            if (const char found = lists[list].second[layer]; found != '-') {
                volumes[layer] = volume_of(list, static_cast<std::size_t>(found - '0'));
            }
            const char file = lists.front().first[layer];
            level += file == 'e' ? 0.0 : value_of(file) * gain_of(volumes[layer]);
        }
        CHECK(near(context.render(480).back(), level));
    }
}

} // namespace

TEST_CASE("each layer that plays finds its layer in the changed list") {
    // Another order, and other files.
    check_lists({{"ab", "01"}, {"ba", "10"}});
    check_lists({{"ab", "01"}, {"cb", "01"}});
    check_lists({{"abc", "012"}, {"cab", "120"}});
    check_lists({{"ab", "01"}, {"cb", "01"}, {"bc", "10"}});
    check_lists({{"ab", "01"}, {"ac", "01"}, {"ab", "01"}});
    // Layers that are gone, and are back.
    check_lists({{"ab", "01"}, {"b", "-0"}, {"c", "-0"}, {"ca", "10"}});
    check_lists({{"ab", "01"}, {"a", "0-"}, {"ac", "0-"}});
    // The same file two or three times.
    check_lists({{"aa", "01"}, {"ca", "01"}, {"cb", "01"}});
    check_lists({{"aaa", "012"}, {"aca", "012"}});
    check_lists({{"ab", "01"}, {"aa", "01"}});
    check_lists({{"baa", "012"}, {"aab", "201"}});
    check_lists({{"aa", "01"}, {"a", "0-"}, {"aa", "01"}});
    // A layer that does not play: an empty file, and one that waits.
    check_lists({{"ae", "01"}, {"e", "-0"}});
    check_lists({{"a", "0"}, {"ab", "0"}, {"b", "-"}});
    // The section is gone and back.
    check_lists({{"ab", "01"}, {"", "--"}, {"ab", "01"}});
    check_lists({{"ab", "01"}, {"", "--"}, {"ba", "10"}});
    check_lists({{"ab", "01"}, {"", "--"}, {"b", "-0"}});
    check_lists({{"ab", "01"}, {"b", "-0"}, {"", "--"}, {"ab", "01"}});
    check_lists({{"aa", "01"}, {"", "--"}, {"aa", "01"}});
}

TEST_CASE("a layer that is gone does not take the place of a later layer") {
    const std::string piece = fight("decoded");
    Playing playing(piece + calm("{ sound = 'one.wav' }, { sound = 'half.wav' }"));
    playing.change(piece + calm("{ sound = 'half.wav' }"));
    CHECK(near(playing.level(), 1.5));
    playing.change(piece + calm("{ sound = 'tenth.wav', volume_db = -6 }"));
    CHECK(near(playing.level(), 1.0 + (0.5 * gain_of(-6.0))));
}

TEST_CASE("a layer that gets another file follows the game with its old file") {
    const auto file = [](std::string_view sound, std::string_view low) {
        return fight("decoded", danger) + calm("{ sound = 'tenth.wav' }, { sound = '" +
                                               std::string(sound) + "', " + curve(low) + " }");
    };
    Playing playing(file("one.wav", "-20"));
    CHECK(near(playing.level(), 0.1 + gain_of(-10.0)));
    playing.change(file("half.wav", "-40"));
    CHECK(near(playing.level(), 0.1 + gain_of(-20.0)));
    rkau_param_id param = 0;
    REQUIRE(rkau_param_find(playing.context.get(), "danger", 6, &param) == RKAU_OK);
    const rkau_music_id music = find_music(playing.context.get(), "fight");
    CHECK(rkau_music_set_param(playing.context.get(), music, param, 1.0F) == RKAU_OK);
    playing.context.update();
    CHECK(near(playing.level(), 0.1 + 1.0));
    // With no piece, there is no parameter to set.
    playing.change("");
    CHECK(rkau_music_set_param(playing.context.get(), music, param, 0.0F) == RKAU_ERROR_NOT_FOUND);
    CHECK(near(playing.level(), 0.1 + 1.0));
}

TEST_CASE("a value that the game set stays over a change of the event file") {
    const std::string layers = calm("{ sound = 'one.wav', " + curve("-20") + " }");
    const auto file = [&](std::string_view keys) {
        return fight("decoded", "params.danger = { " + std::string(keys) + " }\n") + layers;
    };
    Playing playing(file("range = [0, 1], default = 0.5"));
    CHECK(near(playing.level(), gain_of(-10.0)));
    // The game did not set the value: the new default counts, with smoothing.
    playing.change(file("range = [0, 1], default = 0.8, smoothing = 0.1"));
    CHECK(near(playing.level(), gain_of(-10.0)));
    CHECK(near(playing.level(), gain_of(-8.0)));
    static_cast<void>(playing.context.render(4800));
    CHECK(near(playing.level(), gain_of(-4.0)));

    rkau_param_id param = 0;
    REQUIRE(rkau_param_find(playing.context.get(), "danger", 6, &param) == RKAU_OK);
    REQUIRE(rkau_music_set_param(playing.context.get(), find_music(playing.context.get(), "fight"),
                                 param, 1.0F) == RKAU_OK);
    static_cast<void>(playing.context.render(4800));
    playing.change(file("range = [0, 1], default = 0.2"));
    CHECK(near(playing.level(), 1.0));
    // It moves into a smaller range.
    playing.change(fight("decoded", "params.danger = { range = [0, 0.5] }\n") +
                   calm("{ sound = 'one.wav', curves = [{ param = 'danger', target = 'volume_db', "
                        "points = [[0, -20], [0.5, -10]] }] }"));
    CHECK(near(playing.level(), gain_of(-10.0)));
    // It also stays while the piece is not in the file.
    playing.change("");
    CHECK(near(playing.level(), gain_of(-10.0)));
    playing.change(file("range = [0, 1]"));
    CHECK(near(playing.level(), gain_of(-10.0)));
}

TEST_CASE("a changed fade out counts for the section that plays") {
    const std::string battle = fight_section("battle", "tenth.wav", "change_at = 'beat'");
    Playing playing(fight("decoded") + fight_section("calm", "one.wav", "fade_out = 0") + battle);
    playing.change(fight("decoded") + fight_section("calm", "one.wav", "fade_out = 0.1") + battle);
    CHECK(playing.context.play("battle") == RKAU_OK);
    playing.context.settle();
    static_cast<void>(playing.context.render(fight_beat - 480));
    const std::vector<float> samples = playing.context.render(9600);
    CHECK(near(samples[2399], 0.1 + 0.5));
    CHECK(near(samples[4799], 0.1));
}

TEST_CASE("a section that waits for its start takes all of the changed file") {
    for (const std::string_view mode : load_modes) {
        const std::string first = fight_section("calm", "half.wav", "fade_out = 0");
        Playing playing(fight(mode) + first + fight_section("battle", "one.wav"));
        CHECK(playing.context.play("battle") == RKAU_OK);
        playing.context.settle();
        CHECK(near(playing.level(), 0.5));
        playing.change(fight(mode) + first +
                       "[music.fight.sections.battle]\nbars = 1\nchange_at = 'beat'\n"
                       "layers = [{ sound = 'ramp.wav', volume_db = -6 }]\n");
        const std::vector<float> before = playing.context.render(fight_beat - 960);
        CHECK(near(before.back(), 0.5));
        std::vector<float> wanted = ramp_from(0, fight_bar);
        for (float& sample : wanted) {
            sample *= static_cast<float>(gain_of(-6.0));
        }
        CHECK(max_difference(playing.context.render(fight_bar), wanted) < tolerance);
        // One bar long now.
        CHECK(max_difference(playing.context.render(fight_bar), wanted) < tolerance);
    }
}

TEST_CASE("the tempo, the bars and the files change when the section starts again") {
    for (const std::string_view mode : load_modes) {
        Playing playing(fight(mode) + calm("{ sound = 'ramp.wav' }"), 0);
        // The section is half as long now, with another file.
        const std::string changed = "[music.fight]\nbpm = 240\nbeats_per_bar = 2\nload = '" +
                                    std::string(mode) +
                                    "'\n[music.fight.sections.calm]\nbars = 1\n"
                                    "layers = [{ sound = 'half.wav' }]\n";
        static_cast<void>(playing.context.render(480));
        playing.change(changed);
        std::vector<float> wanted = ramp_from(480, fight_length - 480);
        const std::vector<float> pass = ramp_from(0, fight_length);
        wanted.insert(wanted.end(), pass.begin(), pass.end());
        CHECK(max_difference(playing.context.render(wanted.size()), wanted) < tolerance);
        CHECK(playing.context.play() == RKAU_OK);
        playing.context.settle();
        CHECK(max_difference(playing.context.render(4800), ramp_from(0, 4800)) < tolerance);
        CHECK(rkau_music_stop(playing.context.get(), 0.0F) == RKAU_OK);
        playing.context.update();
        CHECK(playing.context.play() == RKAU_OK);
        playing.context.settle();
        CHECK(near(playing.level(), 0.5));
    }
}

TEST_CASE("a changed end of the section that plays counts for its pass") {
    const std::string piece = fight("decoded");
    const std::string others =
        fight_section("one", "one.wav") + fight_section("tenth", "tenth.wav");
    const auto file = [&](std::string_view keys) {
        return piece + fight_section("calm", "half.wav", keys) + others;
    };
    // The levels 480 frames after the end of the first pass.
    const auto level_after = [&](std::string_view before, std::string_view after) {
        Playing playing(file(before));
        playing.change(file(after));
        static_cast<void>(playing.context.render(fight_length - 480));
        return playing.level();
    };
    CHECK(near(level_after("", ""), 0.5));
    CHECK(near(level_after("", "next = 'one'"), 1.0));
    CHECK(near(level_after("next = 'tenth'", "next = 'one'"), 1.0));
    CHECK(near(level_after("next = 'tenth'", ""), 0.5));
    CHECK(near(level_after("next = 'tenth'", "loop = false"), 0.0));
    CHECK(near(level_after("loop = false", "next = 'tenth'"), 0.1));
    CHECK(near(level_after("loop = false", ""), 0.5));
}

TEST_CASE("a next section that no file could play follows when the changed file gives it one") {
    const std::string first = fight("decoded") + fight_section("calm", "half.wav", "next = 'win'");
    Playing playing(first + fight_section("win", "missing.wav"));
    CHECK(near(playing.context.render(fight_length).back(), 0.5));
    playing.change(first + fight_section("win", "one.wav"));
    CHECK(near(playing.context.render(fight_length).back(), 1.0));
}

TEST_CASE("a next section that starts while the changed file names another one gives way") {
    MusicContext context([](rkau_context_desc& desc) { desc.max_commands = 1; });
    context.add("half.wav", constant_wav(0.5, fight_length));
    context.add("one.wav", constant_wav(1.0, fight_length));
    context.add("tenth.wav", constant_wav(0.1, fight_length));
    const auto file = [](std::string_view next) {
        return fight("decoded") + fight_section("calm", "half.wav", next) +
               fight_section("one", "one.wav") +
               fight_section("tenth", "tenth.wav", "fade_out = 0");
    };
    CHECK(context.load(file("next = 'tenth'")) == RKAU_OK);
    CHECK(context.play() == RKAU_OK);
    static_cast<void>(context.render(fight_length - 480));
    CHECK(context.change("events.toml", file("next = 'one'")) == RKAU_OK);
    // This command fills the queue, and "tenth" starts before the next one.
    CHECK(rkau_context_set_mono(context.get(), 1) == RKAU_OK);
    context.update();
    constexpr std::size_t frames = 4800;
    std::vector<float> block(frames * 2);
    CHECK(rkau_context_render(context.get(), block.data(), frames) == RKAU_OK);
    CHECK(near(block.back(), 0.1));
    // The music goes back to "calm" at the next bar, and then on to "one".
    static_cast<void>(context.render(fight_bar + 4800));
    CHECK(near(context.render(4800).back(), 0.5));
    CHECK(near(context.render(fight_length).back(), 1.0));
}

TEST_CASE("a bus stop with the fade of the event file uses the changed fade out") {
    const auto file = [](std::string_view keys) {
        return fight("decoded") + fight_section("calm", "one.wav", keys);
    };
    Playing playing(file("fade_out = 0"));
    playing.change(file("fade_out = 0.1"));
    rkau_bus_id master = 0;
    REQUIRE(rkau_bus_find(playing.context.get(), "master", 6, &master) == RKAU_OK);
    CHECK(rkau_bus_stop_all(playing.context.get(), master, RKAU_FADE_EVENT) == RKAU_OK);
    playing.context.update();
    CHECK(near(playing.context.render(2400).back(), 0.5));
}

TEST_CASE("a section that waits takes the changed file when the game asks for it again") {
    for (const std::string_view mode : load_modes) {
        const std::string first = fight(mode) + fight_section("calm", "half.wav", "fade_out = 0");
        Playing playing(first + fight_section("battle", "one.wav"));
        CHECK(playing.context.play("battle") == RKAU_OK);
        playing.context.settle();
        CHECK(playing.context.change("events.toml", first + fight_section("battle", "tenth.wav")) ==
              RKAU_OK);
        // The game asks for its section in each frame.
        CHECK(playing.context.play("battle") == RKAU_OK);
        playing.context.settle();
        CHECK(near(playing.context.render(fight_bar).back(), 0.1));
    }
}

TEST_CASE("a reload does not bring back a section that a bus stop took away") {
    const std::string text =
        fight("decoded") + fight_section("calm", "half.wav") + fight_section("battle", "one.wav");
    Playing playing(text);
    CHECK(playing.context.play("battle") == RKAU_OK);
    playing.context.settle();
    rkau_bus_id master = 0;
    REQUIRE(rkau_bus_find(playing.context.get(), "master", 6, &master) == RKAU_OK);
    CHECK(rkau_bus_stop_all(playing.context.get(), master, 0.0F) == RKAU_OK);
    playing.change(text);
    CHECK(near(playing.context.render(fight_length).back(), 0.0));
}

TEST_CASE("a reload right before the next section starts does not send the music back") {
    for (const std::uint32_t max_commands : {1U, 64U}) {
        MusicContext context([&](rkau_context_desc& desc) { desc.max_commands = max_commands; });
        context.add("half.wav", constant_wav(0.5, fight_length));
        context.add("one.wav", constant_wav(1.0, fight_length));
        context.add("tenth.wav", constant_wav(0.1, fight_length));
        const std::string text =
            fight("decoded") + fight_section("calm", "half.wav", "next = 'win'") +
            fight_section("win", "one.wav", "next = 'lose'") + fight_section("lose", "tenth.wav");
        CHECK(context.load(text) == RKAU_OK);
        CHECK(context.play() == RKAU_OK);
        // The commands of the start can need more than one block.
        while (context.render(480).back() == 0.0F) {
        }
        static_cast<void>(context.render(fight_length - 960));
        CHECK(context.change("events.toml", text) == RKAU_OK);
        if (max_commands == 1) {
            // This command fills the queue in the update.
            CHECK(rkau_context_set_mono(context.get(), 1) == RKAU_OK);
            context.update();
        }
        constexpr std::size_t frames = 4800;
        std::vector<float> block(frames * 2);
        CHECK(rkau_context_render(context.get(), block.data(), frames) == RKAU_OK);
        CHECK(near(block.back(), 1.0));
        // One pass of "win", and then its own next section.
        const std::vector<float> rest = context.render(fight_length + 480 - frames);
        CHECK(max_difference(rest, std::vector<float>(rest.size(), 1.0F)) < tolerance);
        CHECK(near(context.render(480).back(), 0.1));
    }
}

TEST_CASE("a call of the game in the frame of a reload counts, and not the section that waits") {
    const std::string text = fight("decoded") + fight_section("calm", "half.wav", "fade_out = 0") +
                             fight_section("battle", "one.wav") + fight_section("win", "tenth.wav");
    Playing playing(text);
    CHECK(playing.context.play("battle") == RKAU_OK);
    playing.context.settle();
    CHECK(playing.context.play("win") == RKAU_OK);
    playing.change(text);
    CHECK(near(playing.context.render(fight_bar).back(), 0.1));
}

TEST_CASE("a section that waits and that the changed file does not have does not start") {
    Playing playing(fight("decoded") + fight_section("calm", "half.wav") +
                    fight_section("battle", "one.wav"));
    CHECK(playing.context.play("battle") == RKAU_OK);
    playing.context.settle();
    playing.change(fight("decoded") + fight_section("calm", "half.wav"));
    CHECK(near(playing.context.render(2 * fight_length).back(), 0.5));
}

TEST_CASE("a section that starts while its changed file comes in takes the new values") {
    MusicContext context([](rkau_context_desc& desc) { desc.max_commands = 1; });
    context.add("half.wav", constant_wav(0.5, fight_length));
    context.add("ramp.wav", ramp_wav(fight_length));
    const auto file = [](std::string_view keys) {
        return fight("decoded") + fight_section("calm", "half.wav", "fade_out = 0") +
               fight_section("battle", "ramp.wav", "change_at = 'beat'\n" + std::string(keys));
    };
    CHECK(context.load(file("loop = false")) == RKAU_OK);
    CHECK(context.play() == RKAU_OK);
    static_cast<void>(context.render(4800));
    CHECK(context.play("battle") == RKAU_OK);
    static_cast<void>(context.render(fight_beat - 4800));
    CHECK(context.change("events.toml", file("fade_out = 0")) == RKAU_OK);
    // This command fills the queue, and "battle" starts before the next one.
    CHECK(rkau_context_set_mono(context.get(), 1) == RKAU_OK);
    context.update();
    constexpr std::size_t frames = 2400;
    std::vector<float> block(frames * 2);
    CHECK(rkau_context_render(context.get(), block.data(), frames) == RKAU_OK);
    // The next frame of the ramp, which started in the block.
    const auto next = static_cast<std::size_t>(std::lround(block.back() * 1e5F));
    REQUIRE(next < frames);
    const std::size_t rest = fight_length - next;
    CHECK(max_difference(context.render(rest), ramp_from(next, rest)) < tolerance);
    CHECK(max_difference(context.render(fight_length), ramp_from(0, fight_length)) < tolerance);
    // Its new fade out counts too.
    CHECK(context.play() == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(fight_bar));
    CHECK(near(context.render(1).back(), 0.5));
}

TEST_CASE("a section of another event file waits on over a change") {
    Playing playing(fight("stream") + fight_section("calm", "half.wav") +
                    fight_section("battle", "one.wav"));
    CHECK(playing.context.load("", "more.toml") == RKAU_OK);
    CHECK(playing.context.play("battle") == RKAU_OK);
    playing.context.settle();
    const std::size_t opens = playing.context.host.streams.opens();
    CHECK(playing.context.change("more.toml", "[events.a]\nsounds = ['half.wav']\n") == RKAU_OK);
    CHECK(playing.context.render(fight_bar).back() > 1.0F);
    // The files of the section did not open again.
    CHECK(playing.context.host.streams.opens() == opens);
}

TEST_CASE("a changed event file with an error keeps the volumes and the curves of the music") {
    const std::string piece = fight("decoded", danger);
    Playing playing(piece + calm("{ sound = 'one.wav', " + curve("-20") + " }"));
    CHECK(playing.context.change(
              "events.toml", piece + calm("{ sound = 'one.wav', volume_db = -40, curves = [{ "
                                          "param = 'anger', target = 'volume_db', "
                                          "points = [[0, 0]] }] }")) == RKAU_ERROR_INVALID_FILE);
    CHECK(playing.context.host.diagnostics.text() ==
          "error events.toml:9:69 'param' must be the name of a parameter of the piece of "
          "music\n");
    CHECK(near(playing.level(), gain_of(-10.0)));
}
