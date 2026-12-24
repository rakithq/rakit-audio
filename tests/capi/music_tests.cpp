// Tests of the pieces of music of event files through the C API.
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

using rakit::test::change_file;
using rakit::test::constant_wav;
using rakit::test::file_changed;
using rakit::test::find_music;
using rakit::test::find_section;
using rakit::test::load_key;
using rakit::test::MixContext;
using rakit::test::MusicContext;
using rakit::test::one_layer;
using rakit::test::piece;
using rakit::test::section;
using rakit::test::section_length;

namespace {

// The piece "fight" with the sections "calm" and "battle".
std::string fight() {
    return piece("fight") + section("fight", "calm", one_layer) +
           section("fight", "battle", one_layer);
}

// Changes the sample rate of `changed`, whose frames have the value `value`, in
// a section with the layers one.wav (0.25) and two.wav (0.5), and back.
void check_changed_rate(std::string_view mode, const std::string& changed, double value) {
    MusicContext context;
    context.add("one.wav", constant_wav(0.25, section_length));
    context.add("two.wav", constant_wav(0.5, section_length));
    REQUIRE(context.load(piece("fight", load_key(mode)) +
                         section("fight", "calm",
                                 "{ sound = 'one.wav' }, { sound = 'two.wav' }")) == RKAU_OK);
    CHECK(context.change(changed, constant_wav(value, 22050, 44100)) == RKAU_OK);
    CHECK(context.host.diagnostics.text() ==
          "warning " + changed +
              ":0:0 the sound file 'two.wav' has another sample rate than the first layer of its "
              "section; the section plays without it\n");
    REQUIRE(context.play() == RKAU_OK);
    context.settle();
    CHECK(std::abs(context.render(1000).back() - 0.25F) < 0.0001F);
    REQUIRE(rkau_music_stop(context.get(), 0.0F) == RKAU_OK);
    context.update();
    CHECK(context.change(changed, constant_wav(value, section_length)) == RKAU_OK);
    REQUIRE(context.play() == RKAU_OK);
    context.settle();
    CHECK(context.render(1000).back() == 0.75F);
}

} // namespace

TEST_CASE("the game finds a piece of music and its sections by their names") {
    MixContext context;
    REQUIRE(context.load_events(fight() + piece("town") + section("town", "battle", one_layer) +
                                "[events.town]\nsounds = ['tone.wav']\n") == RKAU_OK);
    CHECK(context.host.diagnostics.text().empty());
    const rkau_music_id fight = find_music(context.get(), "fight");
    const rkau_music_id town = find_music(context.get(), "town");
    REQUIRE(fight != 0);
    REQUIRE(town != 0);
    CHECK(fight != town);
    const rkau_music_section_id calm = find_section(context.get(), fight, "calm");
    const rkau_music_section_id battle = find_section(context.get(), fight, "battle");
    CHECK(calm != 0);
    CHECK(battle != 0);
    CHECK(calm != battle);
    // One name has one id in all pieces.
    CHECK(find_section(context.get(), town, "battle") == battle);
}

TEST_CASE("a music name that is not there gives NOT_FOUND, and a bad argument INVALID_ARGUMENT") {
    MixContext context;
    REQUIRE(context.load_events(fight() + piece("town") + section("town", "day", one_layer)) ==
            RKAU_OK);
    const rkau_music_id fight = find_music(context.get(), "fight");
    rkau_music_id music = 99;
    CHECK(rkau_music_find(context.get(), "sea", 3, &music) == RKAU_ERROR_NOT_FOUND);
    CHECK(music == 0);
    music = 99;
    CHECK(rkau_music_find(nullptr, "fight", 5, &music) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(music == 0);
    CHECK(rkau_music_find(context.get(), nullptr, 5, &music) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_music_find(context.get(), "fight", 5, nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_music_find(context.get(), nullptr, 0, &music) == RKAU_ERROR_NOT_FOUND);

    rkau_music_section_id section = 99;
    CHECK(rkau_music_find_section(context.get(), fight, "win", 3, &section) ==
          RKAU_ERROR_NOT_FOUND);
    CHECK(section == 0);
    // Only the other piece has it.
    CHECK(rkau_music_find_section(context.get(), fight, "day", 3, &section) ==
          RKAU_ERROR_NOT_FOUND);
    section = 99;
    CHECK(rkau_music_find_section(context.get(), 0, "calm", 4, &section) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(section == 0);
    CHECK(rkau_music_find_section(context.get(), 3, "calm", 4, &section) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_music_find_section(nullptr, fight, "calm", 4, &section) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_music_find_section(context.get(), fight, nullptr, 4, &section) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_music_find_section(context.get(), fight, "calm", 4, nullptr) ==
          RKAU_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("the ids of the music stay when its event file changes") {
    MixContext context;
    REQUIRE(context.load_events(fight()) == RKAU_OK);
    REQUIRE(context.load_events(piece("town") + section("town", "calm", one_layer), "town.toml") ==
            RKAU_OK);
    const rkau_music_id fight_id = find_music(context.get(), "fight");
    const rkau_music_id town = find_music(context.get(), "town");
    const rkau_music_section_id calm = find_section(context.get(), fight_id, "calm");
    const rkau_music_section_id battle = find_section(context.get(), fight_id, "battle");
    // The sections come in another order, with a new one, after a new piece.
    REQUIRE(change_file(context, "events.toml",
                        piece("sea") + section("sea", "win", one_layer) + piece("fight") +
                            section("fight", "win", one_layer) +
                            section("fight", "battle", one_layer)) == RKAU_OK);
    CHECK(find_music(context.get(), "fight") == fight_id);
    CHECK(find_music(context.get(), "town") == town);
    CHECK(find_section(context.get(), town, "calm") == calm);
    CHECK(find_section(context.get(), fight_id, "battle") == battle);
    CHECK(find_section(context.get(), fight_id, "calm") == 0);
    CHECK(find_section(context.get(), fight_id, "win") != 0);
}

TEST_CASE("the ids of a piece of music that is gone work again when it is back") {
    MixContext context;
    REQUIRE(context.load_events(fight()) == RKAU_OK);
    REQUIRE(context.load_events(piece("town") + section("town", "calm", one_layer), "town.toml") ==
            RKAU_OK);
    const rkau_music_id fight_id = find_music(context.get(), "fight");
    const rkau_music_id town = find_music(context.get(), "town");
    const rkau_music_section_id calm = find_section(context.get(), fight_id, "calm");
    REQUIRE(change_file(context, "events.toml", "") == RKAU_OK);
    CHECK(find_music(context.get(), "fight") == 0);
    CHECK(find_section(context.get(), fight_id, "calm") == 0);
    CHECK(find_section(context.get(), town, "calm") == calm);
    REQUIRE(change_file(context, "events.toml", fight()) == RKAU_OK);
    CHECK(find_music(context.get(), "fight") == fight_id);
    CHECK(find_section(context.get(), fight_id, "calm") == calm);
}

TEST_CASE("a piece of music can be in only one event file") {
    MixContext context;
    REQUIRE(context.load_events(fight()) == RKAU_OK);
    CHECK(context.load_events(piece("town") + section("town", "day", one_layer) + fight(),
                              "more.toml") == RKAU_ERROR_INVALID_FILE);
    CHECK(context.host.diagnostics.text() ==
          "error more.toml:8:8 the piece of music 'fight' is in another event file\n");
    CHECK(find_music(context.get(), "town") == 0);
    // A piece that its file lost can come from another file.
    const rkau_music_id fight_id = find_music(context.get(), "fight");
    REQUIRE(change_file(context, "events.toml", "") == RKAU_OK);
    REQUIRE(context.load_events(fight(), "third.toml") == RKAU_OK);
    CHECK(find_music(context.get(), "fight") == fight_id);
}

TEST_CASE("a changed event file with an error keeps the old music") {
    MixContext context;
    REQUIRE(context.load_events(fight()) == RKAU_OK);
    const rkau_music_id fight_id = find_music(context.get(), "fight");
    CHECK(change_file(context, "events.toml",
                      piece("fight") + section("fight", "win", one_layer) + "bpm = 1\n") ==
          RKAU_ERROR_INVALID_FILE);
    CHECK(find_section(context.get(), fight_id, "calm") != 0);
    CHECK(find_section(context.get(), fight_id, "win") == 0);
}

TEST_CASE("a layer with no sound file gives a warning, and the piece loads") {
    MixContext context;
    REQUIRE(context.load_events(
                piece("fight") +
                section("fight", "calm", "{ sound = 'tone.wav' }, { sound = 'gone.wav' }")) ==
            RKAU_OK);
    CHECK(context.host.diagnostics.text() ==
          "warning events.toml:7:45 the host cannot give the sound file 'gone.wav'\n");
    CHECK(find_section(context.get(), find_music(context.get(), "fight"), "calm") != 0);
    // The sound file comes later: its event file loads again, with no warning.
    context.host.files.add("gone.wav", constant_wav(0.5, 24000));
    CHECK(file_changed(context, "gone.wav") == RKAU_OK);
    CHECK(context.host.diagnostics.text() ==
          "warning events.toml:7:45 the host cannot give the sound file 'gone.wav'\n");
}

TEST_CASE("a layer that does not fit its section gives a warning in both memory load modes") {
    for (const std::string_view mode : {"decoded", "compressed"}) {
        MixContext context;
        context.host.files.add("short.wav", constant_wav(0.5, 23999));
        context.host.files.add("exact.wav", constant_wav(0.5, 24000));
        context.host.files.add("slow.wav", constant_wav(0.5, 44100, 44100));
        REQUIRE(context.load_events(piece("fight", "load = '" + std::string(mode) + "'\n") +
                                    section("fight", "calm",
                                            "{ sound = 'exact.wav' },\n{ sound = 'short.wav' },\n"
                                            "{ sound = 'slow.wav' }")) == RKAU_OK);
        CHECK(context.host.diagnostics.text() ==
              "warning events.toml:8:11 the sound file 'short.wav' has fewer frames than the bars "
              "of its section; the rest of the section is silent\n"
              "warning events.toml:9:11 the sound file 'slow.wav' has another sample rate than the "
              "first layer of its section; the section plays without it\n");
    }
}

TEST_CASE("a piece that needs more streams than the context has gives a warning") {
    const std::string one = "{ sound = 'tone.wav' }";
    const std::string two = one + ", " + one;
    const auto warnings = [&](std::string_view mode, std::uint32_t streams,
                              const std::string& sections) {
        MusicContext context([&](rkau_context_desc& desc) { desc.max_streams = streams; });
        context.add("tone.wav", constant_wav(0.5, 24000));
        CHECK(context.load(piece("fight", load_key(mode)) + sections) == RKAU_OK);
        return context.host.diagnostics.text();
    };
    const std::string three_sections = section("fight", "calm", one) +
                                       section("fight", "battle", two) +
                                       section("fight", "win", one);
    CHECK(warnings("stream", 3, three_sections).empty());
    CHECK(warnings("decoded", 2, three_sections).empty());
    CHECK(warnings("stream", 2, three_sections) ==
          "warning events.toml:1:8 the piece of music 'fight' needs more streams than the context "
          "has for two of its sections: the music cannot change between them\n");
    CHECK(warnings("stream", 2, section("fight", "calm", two)).empty());
    CHECK(warnings("stream", 1, section("fight", "calm", two)) ==
          "warning events.toml:1:8 the piece of music 'fight' has a section that needs more "
          "streams than the context has: it cannot play\n");
}

TEST_CASE("a sound file that becomes shorter than its section gives a warning") {
    MixContext context;
    REQUIRE(context.load_events(fight()) == RKAU_OK);
    CHECK(change_file(context, "tone.wav", constant_wav(0.5, 100)) == RKAU_OK);
    CHECK(context.host.diagnostics.text() ==
          "warning tone.wav:0:0 the sound file 'tone.wav' has fewer frames than the bars of its "
          "section; the rest of the section is silent\n");
}

TEST_CASE("a layer that gets another sample rate gives a warning, and is back after a repair") {
    for (const std::string_view mode : {"decoded", "compressed"}) {
        // The first layer tells the rate: when it changes, the other one does
        // not play.
        check_changed_rate(mode, "one.wav", 0.25);
        check_changed_rate(mode, "two.wav", 0.5);
    }
}

TEST_CASE("each layer that its section plays without gives one warning") {
    MixContext context;
    for (const char* const name : {"one.wav", "two.wav", "three.wav"}) {
        context.host.files.add(name, constant_wav(0.25, 24000));
    }
    REQUIRE(context.load_events(
                piece("fight") +
                section("fight", "calm", "{ sound = 'one.wav' }, { sound = 'two.wav' }") +
                section("fight", "battle", "{ sound = 'one.wav' }, { sound = 'three.wav' }") +
                section("fight", "win", "{ sound = 'one.wav' }, { sound = 'two.wav' }")) ==
            RKAU_OK);
    // The first layer of all sections changes, and is too short now.
    CHECK(change_file(context, "one.wav", constant_wav(0.25, 100, 44100)) == RKAU_OK);
    const std::string other =
        "' has another sample rate than the first layer of its section; the section plays "
        "without it\n";
    CHECK(context.host.diagnostics.text() ==
          "warning one.wav:0:0 the sound file 'two.wav" + other +
              "warning one.wav:0:0 the sound file 'three.wav" + other +
              "warning one.wav:0:0 the sound file 'one.wav' has fewer frames than the bars of its "
              "section; the rest of the section is silent\n");
}

TEST_CASE("a layer that has another sample rate at the load plays after a repair") {
    MusicContext context;
    context.add("one.wav", constant_wav(0.25, section_length));
    context.add("two.wav", constant_wav(0.5, 22050, 44100));
    REQUIRE(context.load(piece("fight") +
                         section("fight", "calm",
                                 "{ sound = 'one.wav' }, { sound = 'two.wav' }")) == RKAU_OK);
    CHECK(context.change("two.wav", constant_wav(0.5, section_length)) == RKAU_OK);
    REQUIRE(context.play() == RKAU_OK);
    context.settle();
    CHECK(context.render(1000).back() == 0.75F);
}

TEST_CASE("an empty sound file does not tell the sample rate of its section") {
    for (const std::string_view mode : {"decoded", "compressed", "stream"}) {
        MusicContext context;
        context.add("empty.wav", constant_wav(0.0, 0, 44100));
        context.add("one.wav", constant_wav(0.25, section_length));
        REQUIRE(context.load(piece("fight", load_key(mode)) +
                             section("fight", "calm",
                                     "{ sound = 'empty.wav' }, { sound = 'one.wav' }")) == RKAU_OK);
        REQUIRE(context.play() == RKAU_OK);
        context.settle();
        CHECK(context.render(1000).back() == 0.25F);
        CHECK(!context.host.diagnostics.text().contains("another sample rate"));
    }
}

TEST_CASE("a piece of music whose bus is not in the mix gives a warning") {
    MixContext context;
    REQUIRE(context.load_events(piece("fight", "load = 'decoded'\nbus = 'music'\n") +
                                section("fight", "calm", one_layer)) == RKAU_OK);
    CHECK(context.host.diagnostics.text().empty());
    REQUIRE(context.load_mix("[bus.sfx]\n") == RKAU_OK);
    constexpr std::string_view warning =
        "warning events.toml:5:7 the bus 'music' of the piece of music 'fight' is not in the mix; "
        "the music plays on the master bus\n";
    CHECK(context.host.diagnostics.text() == warning);
    REQUIRE(change_file(context, "mix.toml", "[bus.music]\n") == RKAU_OK);
    CHECK(context.host.diagnostics.text() == warning);
}

TEST_CASE("a load of music out of memory at each allocation changes nothing and leaks nothing") {
    rkau_result result = RKAU_ERROR_OUT_OF_MEMORY;
    std::size_t allowed = 0;
    for (; result != RKAU_OK; ++allowed) {
        MixContext context;
        const std::string more = "[events.beep]\nsounds = ['high.wav']\n" +
                                 piece("town", "load = 'decoded'\nbus = 'music'\n") +
                                 section("town", "calm", one_layer) +
                                 section("town", "night", "{ sound = 'ramp.wav' }");
        REQUIRE(context.load_events(fight()) == RKAU_OK);
        context.host.files.add("more.toml", more);
        context.host.allocator.fail_after(allowed);
        result = rkau_event_file_load(context.get(), "more.toml", 9);
        context.host.allocator.fail_after(1000000);
        const rkau_music_id fight_id = find_music(context.get(), "fight");
        CHECK(find_section(context.get(), fight_id, "calm") != 0);
        CHECK(find_section(context.get(), fight_id, "night") == 0);
        CHECK((find_music(context.get(), "town") != 0) == (result == RKAU_OK));
        CHECK((result == RKAU_OK || result == RKAU_ERROR_OUT_OF_MEMORY));
        // A later load works.
        CHECK(rkau_event_file_load(context.get(), "more.toml", 9) ==
              (result == RKAU_OK ? RKAU_ERROR_INVALID_ARGUMENT : RKAU_OK));
        CHECK(find_section(context.get(), find_music(context.get(), "town"), "night") != 0);
    }
    CHECK(allowed > 10);
}
