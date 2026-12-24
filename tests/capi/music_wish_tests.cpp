// Tests of the changes of the music when the files are late, when the game
// asks again before a change came, and when the bus of the music pauses.
#include "golden_audio.hpp"
#include "mix_context.hpp"
#include "music_support.hpp"
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_test.hpp"
#include "reload_support.hpp"
#include "test_host.hpp"
#include "wav_bytes.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::all_are;
using rakit::test::constant_wav;
using rakit::test::debug_voices;
using rakit::test::fight;
using rakit::test::fight_section;
using rakit::test::find_music;
using rakit::test::load_key;
using rakit::test::make_wav;
using rakit::test::max_difference;
using rakit::test::MemoryStreams;
using rakit::test::MusicContext;
using rakit::test::peak;
using rakit::test::ramp_from;
using rakit::test::ramp_wav;
using rakit::test::WavEncoding;
using rakit::test::WavSpec;

namespace {

constexpr float tolerance = 1e-6F;
constexpr std::size_t beat = rakit::test::fight_beat;
constexpr std::size_t bar = rakit::test::fight_bar;
constexpr std::size_t length = rakit::test::fight_length;

void add_files(MusicContext& context) {
    context.add("ramp.wav", ramp_wav(length));
    context.add("one.wav", constant_wav(0.25, length));
    context.add("two.wav", constant_wav(0.5, length));
}

// Three sections: "calm" plays 0.25, "battle" 0.5, and "win" the ramp. No
// section fades out.
std::string sections(std::string_view mode, std::string_view change_at) {
    const std::string keys = "fade_out = 0\nchange_at = '" + std::string(change_at) + "'";
    return fight(mode) + fight_section("calm", "one.wav", keys) +
           fight_section("battle", "two.wav", keys) + fight_section("win", "ramp.wav", keys);
}

// A second piece "town" that streams, with the ramp.
std::string town(std::string_view keys) {
    return "[music.town]\nbpm = 60\nload = 'stream'\n[music.town.sections.day]\nbars = 1\n"
           "layers = [{ sound = 'ramp.wav' }]\n" +
           std::string(keys) + "\n";
}

// A piece with one section, on the bus with its name.
std::string piece_on_bus(std::string_view name, std::string_view file) {
    std::string text = "[music.";
    text.append(name).append("]\nbpm = 240\nbeats_per_bar = 2\nload = 'decoded'\nbus = '");
    text.append(name).append("'\n[music.").append(name).append(".sections.all]\nbars = 2\n");
    text.append("layers = [{ sound = '").append(file).append("' }]\n");
    return text;
}

rkau_result play_town(const MusicContext& context) {
    return rkau_music_play(context.get(), find_music(context.get(), "town"), 0);
}

rkau_bus_id find_bus(const MusicContext& context, std::string_view name) {
    rkau_bus_id bus = 0;
    CHECK(rkau_bus_find(context.get(), name.data(), name.size(), &bus) == RKAU_OK);
    return bus;
}

std::size_t voice_count(const MusicContext& context) {
    return debug_voices(context).size();
}

} // namespace

TEST_CASE("files that are not ready move the change to the next bar or beat") {
    const auto start_of = [](std::string_view change_at, std::size_t ready) {
        MusicContext context;
        add_files(context);
        context.start(sections("decoded", "bar") +
                      town("change_at = '" + std::string(change_at) + "'"));
        context.host.streams.set_mode(MemoryStreams::Mode::deferred);
        std::vector<float> played = context.late_frame();
        CHECK(play_town(context) == RKAU_OK);
        while (played.size() < ready) {
            const std::vector<float> frame = context.late_frame();
            played.insert(played.end(), frame.begin(), frame.end());
        }
        CHECK(all_are(played, 0.25F));
        context.settle();
        const std::vector<float> rest = context.render(2 * length);
        const auto change =
            std::ranges::find_if(rest, [](float sample) { return sample != 0.25F; });
        const auto frames = static_cast<std::size_t>(change - rest.begin());
        CHECK(frames + 480 < rest.size());
        CHECK(max_difference({change, change + 480}, ramp_from(0, 480)) < tolerance);
        return ready + frames;
    };
    CHECK(start_of("beat", 24000) == bar);
    CHECK(start_of("beat", 12480) == bar);
    CHECK(start_of("bar", 24480) == length);
    CHECK(start_of("bar", 23520) == bar);
    CHECK(start_of("end", 48480) == 2 * length);
    CHECK(start_of("now", 5280) == 5280);
}

TEST_CASE("the last call of the game wins before the change") {
    for (const std::string_view mode : rakit::test::load_modes) {
        MusicContext context;
        add_files(context);
        context.start(sections(mode, "bar"));
        static_cast<void>(context.render(960));
        // "battle" waits in the mixer at the second call.
        CHECK(context.play("battle") == RKAU_OK);
        context.settle();
        static_cast<void>(context.render(960));
        CHECK(context.play("win") == RKAU_OK);
        context.settle();
        CHECK(all_are(context.render(bar - 1920), 0.25F));
        CHECK(max_difference(context.render(960), ramp_from(0, 960)) < tolerance);
        CHECK(voice_count(context) == 1);
    }
}

TEST_CASE("a call for the section that plays takes the change back") {
    for (const std::string_view mode : rakit::test::load_modes) {
        MusicContext context;
        add_files(context);
        context.start(sections(mode, "bar"));
        static_cast<void>(context.render(960));
        CHECK(context.play("battle") == RKAU_OK);
        context.settle();
        static_cast<void>(context.render(960));
        CHECK(context.play("calm") == RKAU_OK);
        CHECK(all_are(context.render(2 * length), 0.25F));
        CHECK(voice_count(context) == 1);
        // The next change works.
        CHECK(context.play("win") == RKAU_OK);
        CHECK(all_are(context.render(bar - 1920), 0.25F));
        CHECK(max_difference(context.render(960), ramp_from(0, 960)) < tolerance);
    }
}

TEST_CASE("a change that starts right before the game takes it back is made again") {
    MusicContext context;
    add_files(context);
    context.start(sections("decoded", "beat"));
    static_cast<void>(context.render(960));
    CHECK(context.play("battle") == RKAU_OK);
    context.settle();
    // The section starts with no update of the game after it.
    std::vector<float> block(std::size_t{beat} * 2);
    CHECK(rkau_context_render(context.get(), block.data(), beat) == RKAU_OK);
    CHECK(block.back() == 0.5F);
    CHECK(context.play("calm") == RKAU_OK);
    // It started on the first beat, 960 frames before the end of the block.
    CHECK(all_are(context.render(beat - 960), 0.5F));
    CHECK(all_are(context.render(length), 0.25F));
    CHECK(voice_count(context) == 1);
}

TEST_CASE("a stop ends the music and the change that waits") {
    for (const bool stops_bus : {false, true}) {
        MusicContext context;
        add_files(context);
        context.start(sections("stream", "bar"));
        static_cast<void>(context.render(960));
        CHECK(context.play("battle") == RKAU_OK);
        context.settle();
        static_cast<void>(context.render(480));
        CHECK((stops_bus ? rkau_bus_stop_all(context.get(), find_bus(context, "master"), 0.0F)
                         : rkau_music_stop(context.get(), 0.0F)) == RKAU_OK);
        context.update();
        CHECK(peak(context.render(2 * length)) == 0.0F);
        CHECK(voice_count(context) == 0);
        // With no music, a section does not wait for a bar.
        CHECK(context.play("win") == RKAU_OK);
        context.settle();
        CHECK(max_difference(context.render(960), ramp_from(0, 960)) < tolerance);
    }
}

TEST_CASE("a section starts at once while the music fades out after a stop") {
    MusicContext context;
    add_files(context);
    context.start(sections("decoded", "end"));
    static_cast<void>(context.render(960));
    CHECK(rkau_music_stop(context.get(), 1.0F) == RKAU_OK);
    context.update();
    static_cast<void>(context.render(480));
    CHECK(context.play("battle") == RKAU_OK);
    context.settle();
    CHECK(context.render(480).front() > 0.7F);
}

TEST_CASE("a change goes to another piece with its own tempo") {
    for (const std::string_view mode : rakit::test::load_modes) {
        MusicContext context;
        add_files(context);
        context.start(sections(mode, "bar") + town("change_at = 'beat'\nloop = false"));
        static_cast<void>(context.render(beat + 960));
        CHECK(play_town(context) == RKAU_OK);
        context.settle();
        CHECK(all_are(context.render(beat - 960), 0.25F));
        // "day" has 4 beats of a second: the file is only its first one.
        CHECK(max_difference(context.render(length), ramp_from(0, length)) < tolerance);
        CHECK(peak(context.render(3 * length)) == 0.0F);
        CHECK(voice_count(context) == 0);
    }
}

TEST_CASE("a pause of the bus holds the beat and the change") {
    for (const std::string_view mode : rakit::test::load_modes) {
        MusicContext context;
        add_files(context);
        CHECK(context.load_mix("[bus.music]\n") == RKAU_OK);
        const std::string text = "[music.fight]\nbus = 'music'\n";
        std::string toml = sections(mode, "bar");
        toml.replace(0, std::string_view("[music.fight]\n").size(), text);
        context.start(toml);
        static_cast<void>(context.render(960));
        CHECK(context.play("win") == RKAU_OK);
        context.settle();
        const rkau_bus_id bus = find_bus(context, "music");
        std::size_t played = 960;
        const auto count_music = [&](const std::vector<float>& samples) {
            played += static_cast<std::size_t>(
                std::ranges::count_if(samples, [](float sample) { return sample != 0.0F; }));
        };
        CHECK(rkau_bus_set_paused(context.get(), bus, 1) == RKAU_OK);
        context.update();
        const std::vector<float> ramp_down = context.render(960);
        count_music(ramp_down);
        CHECK(ramp_down.back() == 0.0F);
        CHECK(peak(context.render(2 * length)) == 0.0F);
        CHECK(rkau_bus_set_paused(context.get(), bus, 0) == RKAU_OK);
        context.update();
        const std::vector<float> ramp_up = context.render(960);
        // The last frame of a ramp down plays with the volume 0.
        const std::size_t before = played + 960;
        const std::vector<float> rest = context.render(bar);
        const auto change =
            std::ranges::find_if(rest, [](float sample) { return sample != 0.25F; });
        const std::size_t frame = before + static_cast<std::size_t>(change - rest.begin());
        CHECK(ramp_up.back() == 0.25F);
        CHECK(frame + 1 >= bar);
        CHECK(frame <= bar);
        CHECK(max_difference({change, change + 480}, ramp_from(0, 480)) < tolerance);
    }
}

TEST_CASE("a section on another bus does not wait for a bus that pauses") {
    MusicContext context;
    add_files(context);
    CHECK(context.load_mix("[bus.game]\n[bus.menu]\n") == RKAU_OK);
    CHECK(context.load("[music.fight]\nbpm = 240\nbus = 'game'\nload = 'decoded'\n"
                       "[music.fight.sections.calm]\nbars = 1\n"
                       "layers = [{ sound = 'one.wav' }]\n"
                       "[music.town]\nbpm = 240\nbus = 'menu'\nload = 'decoded'\n"
                       "[music.town.sections.menu]\nbars = 1\n"
                       "layers = [{ sound = 'ramp.wav' }]\n") == RKAU_OK);
    CHECK(context.play() == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(960));
    CHECK(rkau_bus_set_paused(context.get(), find_bus(context, "game"), 1) == RKAU_OK);
    context.update();
    static_cast<void>(context.render(4800));
    CHECK(play_town(context) == RKAU_OK);
    context.settle();
    CHECK(max_difference(context.render(480), ramp_from(0, 480)) < tolerance);
}

TEST_CASE("the changes come with a command queue of the smallest size") {
    for (const std::uint32_t commands : {1U, 2U, 3U}) {
        MusicContext context([&](rkau_context_desc& desc) { desc.max_commands = commands; });
        add_files(context);
        context.start(sections("decoded", "beat"));
        static_cast<void>(context.render(4800));
        for (const std::string_view name : {"battle", "calm", "win", "calm", "battle", "win"}) {
            CHECK(context.play(name) == RKAU_OK);
            context.update();
        }
        static_cast<void>(context.render(length));
        const std::vector<float> played = context.render(length);
        const auto start =
            std::ranges::find_if(played, [](float sample) { return sample == 1e-5F; });
        CHECK(start != played.end());
        CHECK(voice_count(context) == 1);
    }
}

TEST_CASE("a stop with a fade never lets the section that waits play") {
    for (const bool stops_bus : {false, true}) {
        for (const std::string_view mode : {"decoded", "stream"}) {
            MusicContext context;
            add_files(context);
            context.start(sections(mode, "bar"));
            static_cast<void>(context.render(960));
            CHECK(context.play("battle") == RKAU_OK);
            context.settle();
            CHECK((stops_bus ? rkau_bus_stop_all(context.get(), find_bus(context, "master"), 1.0F)
                             : rkau_music_stop(context.get(), 1.0F)) == RKAU_OK);
            context.update();
            const std::vector<float> played = context.render(length);
            CHECK(std::ranges::is_sorted(played, std::ranges::greater()));
            CHECK(played.front() <= 0.25F);
            CHECK(voice_count(context) == 0);
        }
    }
}

TEST_CASE("a bus stop ends the wish for a section that waits for free streams") {
    MusicContext context([](rkau_context_desc& desc) { desc.max_streams = 2; });
    add_files(context);
    context.start(fight("stream") + fight_section("calm", "one.wav") +
                  fight_section("battle", "two.wav", "change_at = 'now'\nfade_out = 1") +
                  fight_section("win", "ramp.wav", "change_at = 'now'"));
    static_cast<void>(context.render(960));
    CHECK(context.play("battle") == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(960));
    // The streams of "calm", which fades out, and of "battle".
    CHECK(context.play("win") == RKAU_OK);
    CHECK(rkau_bus_stop_all(context.get(), find_bus(context, "master"), 0.0F) == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(480));
    CHECK(peak(context.render(length)) == 0.0F);
}

TEST_CASE("a bus stop right after a call does not bring back the section before the call") {
    const auto play = [](const MusicContext& context, std::string_view piece) {
        CHECK(rkau_music_play(context.get(), find_music(context.get(), piece), 0) == RKAU_OK);
    };
    // "one" plays, and the game replaces its call for "two" with one for
    // `last`, whose bus it stops.
    const auto play_after_stop = [&](std::string_view last, std::size_t wait) {
        MusicContext context;
        add_files(context);
        CHECK(context.load_mix("[bus.one]\n[bus.two]\n[bus.three]\n") == RKAU_OK);
        CHECK(context.load(piece_on_bus("one", "one.wav") + piece_on_bus("two", "two.wav") +
                           piece_on_bus("three", "ramp.wav")) == RKAU_OK);
        play(context, "one");
        static_cast<void>(context.render(960));
        play(context, "two");
        static_cast<void>(context.render(wait));
        play(context, last);
        CHECK(rkau_bus_stop_all(context.get(), find_bus(context, last), 0.0F) == RKAU_OK);
        static_cast<void>(context.render(960));
        return context.render(length);
    };
    for (const std::size_t wait : {0U, 960U}) {
        CHECK(all_are(play_after_stop("one", wait), 0.0F));
        CHECK(all_are(play_after_stop("three", wait), 0.25F));
    }
}

TEST_CASE("a bus stop does not end music on another bus") {
    MusicContext context;
    add_files(context);
    CHECK(context.load_mix("[bus.menu]\n") == RKAU_OK);
    context.start(fight("decoded") + fight_section("calm", "one.wav") +
                  "[music.town]\nbpm = 60\nload = 'decoded'\nbus = 'menu'\n"
                  "[music.town.sections.day]\nbars = 1\nlayers = [{ sound = 'ramp.wav' }]\n");
    static_cast<void>(context.render(960));
    CHECK(play_town(context) == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(960));
    CHECK(rkau_bus_stop_all(context.get(), find_bus(context, "menu"), 0.0F) == RKAU_OK);
    context.update();
    CHECK(all_are(context.render(2 * length), 0.25F));
}

TEST_CASE("the debug data show the fade of the section that the music left") {
    MusicContext context;
    add_files(context);
    context.start(fight("decoded") + fight_section("calm", "one.wav", "fade_out = 1") +
                  fight_section("win", "ramp.wav", "change_at = 'now'"));
    static_cast<void>(context.render(960));
    CHECK(context.play("win") == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(480 + 24000));
    const std::vector<rkau_debug_voice> voices = debug_voices(context);
    REQUIRE(voices.size() == 2);
    // Half of the fade.
    const float quietest = std::min(voices[0].loudness_db, voices[1].loudness_db);
    CHECK(std::abs(quietest + 6.02F) < 0.2F);
}

TEST_CASE("the debug data show the ending of a section with no fade") {
    MusicContext context;
    add_files(context);
    context.add("ending.wav", constant_wav(0.5, length + 24000));
    context.start(fight("decoded") + fight_section("calm", "ending.wav", "next = 'win'") +
                  fight_section("win", "ramp.wav"));
    static_cast<void>(context.render(length + 9600));
    const std::vector<rkau_debug_voice> voices = debug_voices(context);
    REQUIRE(voices.size() == 2);
    CHECK(voices[0].loudness_db == 0.0F);
    CHECK(voices[1].loudness_db == 0.0F);
}

TEST_CASE("a stop can shorten the fade of the section that the music left") {
    MusicContext context;
    add_files(context);
    context.start(fight("decoded") + fight_section("calm", "one.wav", "fade_out = 1") +
                  fight_section("win", "ramp.wav", "change_at = 'now'"));
    static_cast<void>(context.render(960));
    CHECK(context.play("win") == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(4800));
    CHECK(voice_count(context) == 2);
    CHECK(rkau_music_stop(context.get(), 0.01F) == RKAU_OK);
    context.update();
    static_cast<void>(context.render(480));
    CHECK(peak(context.render(480)) == 0.0F);
    CHECK(voice_count(context) == 0);
}

TEST_CASE("a stop fades the ending of the section that the music left") {
    MusicContext context;
    add_files(context);
    context.add("ending.wav", constant_wav(0.5, length + 48000));
    context.start(fight("decoded") +
                  fight_section("calm", "ending.wav", "loop = false\nfade_out = 0.1"));
    static_cast<void>(context.render(length + 960));
    // The key fade_out is shorter, but no fade began.
    CHECK(rkau_music_stop(context.get(), 0.5F) == RKAU_OK);
    context.update();
    static_cast<void>(context.render(24000));
    CHECK(peak(context.render(960)) == 0.0F);
}

TEST_CASE("a call for the next section while its files open starts it when its change_at tells") {
    MusicContext context;
    add_files(context);
    context.start(fight("stream") + fight_section("calm", "one.wav", "next = 'win'\nfade_out = 0") +
                  fight_section("win", "ramp.wav"));
    context.host.streams.set_mode(MemoryStreams::Mode::deferred);
    // "calm" starts, then "win" opens.
    CHECK(all_are(context.late_frame(), 0.25F));
    CHECK(all_are(context.late_frame(), 0.25F));
    CHECK(context.host.streams.pending_reads() > 0);
    CHECK(context.play("win") == RKAU_OK);
    CHECK(all_are(context.render(bar - 960), 0.25F));
    CHECK(max_difference(context.render(480), ramp_from(0, 480)) < tolerance);
}

TEST_CASE("a section that waits does not duck the other sounds") {
    MusicContext context;
    add_files(context);
    CHECK(context.load_mix("[bus.sfx]\n[bus.voice]\n[[ducking]]\nwhen = 'voice'\ntarget = 'sfx'\n"
                           "amount_db = 12\nattack_ms = 10\n") == RKAU_OK);
    context.add("quiet.wav", constant_wav(0.0, length));
    CHECK(context.load("[events.tone]\nsounds = ['one.wav']\nloop = true\nbus = 'sfx'\n" +
                       fight("decoded") + fight_section("calm", "quiet.wav") +
                       "[music.town]\nbpm = 240\nbus = 'voice'\nload = 'decoded'\n"
                       "[music.town.sections.day]\nbars = 1\n"
                       "layers = [{ sound = 'quiet.wav' }]\n") == RKAU_OK);
    static_cast<void>(context.play_event("tone"));
    CHECK(context.play() == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(960));
    CHECK(play_town(context) == RKAU_OK);
    context.settle();
    CHECK(all_are(context.render(bar - 960), 0.25F));
    static_cast<void>(context.render(960));
    CHECK(context.render(480).back() < 0.07F);
}

TEST_CASE("music that starts ducks the other sounds from its first frame") {
    MusicContext context;
    add_files(context);
    CHECK(context.load_mix("[bus.sfx]\n[bus.voice]\n[[ducking]]\nwhen = 'voice'\ntarget = 'sfx'\n"
                           "amount_db = 12\nattack_ms = 10\n") == RKAU_OK);
    context.add("quiet.wav", constant_wav(0.0, length));
    CHECK(context.load("[events.tone]\nsounds = ['one.wav']\nloop = true\nbus = 'sfx'\n" +
                       fight("decoded", "bus = 'voice'\n") + fight_section("calm", "quiet.wav")) ==
          RKAU_OK);
    static_cast<void>(context.play_event("tone"));
    context.update();
    static_cast<void>(context.render(960));
    CHECK(context.play() == RKAU_OK);
    // One update sends the layers and their start.
    context.update();
    context.update(0.01F);
    CHECK(context.render(480).back() < 0.07F);
}

TEST_CASE("a section that started before the game took it back plays on when the game wants it") {
    MusicContext context;
    add_files(context);
    context.start(sections("decoded", "beat"));
    static_cast<void>(context.render(960));
    CHECK(context.play("win") == RKAU_OK);
    context.settle();
    // "win" starts with no update of the game after it.
    std::vector<float> block(std::size_t{beat} * 2);
    CHECK(rkau_context_render(context.get(), block.data(), beat) == RKAU_OK);
    CHECK(context.play("calm") == RKAU_OK);
    context.update();
    CHECK(context.play("win") == RKAU_OK);
    CHECK(max_difference(context.render(2 * beat), ramp_from(960, 2 * beat)) < tolerance);
    CHECK(voice_count(context) == 1);
}

TEST_CASE("a section that started since the last update plays on when the game asks for it again") {
    for (const std::string_view change_at : {"now", "beat", "bar"}) {
        for (const bool asks_other : {false, true}) {
            MusicContext context;
            add_files(context);
            context.start(sections("decoded", change_at));
            static_cast<void>(context.render(960));
            CHECK(context.play("win") == RKAU_OK);
            context.settle();
            // "win" starts, and the game does not know it.
            std::vector<float> block(std::size_t{bar} * 2);
            CHECK(rkau_context_render(context.get(), block.data(), bar) == RKAU_OK);
            const auto next = static_cast<std::size_t>(std::lround(block.back() * 1e5F));
            CHECK(context.play(asks_other ? "battle" : "calm") == RKAU_OK);
            CHECK(context.play("win") == RKAU_OK);
            context.update();
            CHECK(max_difference(context.render(length - next), ramp_from(next, length - next)) <
                  tolerance);
            CHECK(max_difference(context.render(length), ramp_from(0, length)) < tolerance);
        }
    }
}

TEST_CASE("the last of two calls in each frame wins, also with slow files") {
    for (const std::string_view mode : rakit::test::load_modes) {
        MusicContext context;
        add_files(context);
        context.start(sections(mode, "bar"));
        context.host.streams.set_mode(MemoryStreams::Mode::deferred);
        const auto play_both = [&](std::size_t frames) {
            std::vector<float> played;
            while (played.size() < frames) {
                CHECK(context.play("calm") == RKAU_OK);
                CHECK(context.play("win") == RKAU_OK);
                const std::vector<float> frame = context.render(480);
                played.insert(played.end(), frame.begin(), frame.end());
            }
            return played;
        };
        CHECK(all_are(play_both(bar), 0.25F));
        CHECK(max_difference(play_both(bar), ramp_from(0, bar)) < tolerance);
        CHECK(voice_count(context) == 1);
    }
}

TEST_CASE("a section that plays once ends in time after a change that the game took back") {
    for (const std::string_view mode : rakit::test::load_modes) {
        for (const std::size_t updates : {1U, 2U, 3U, 10U}) {
            MusicContext context;
            add_files(context);
            context.start(fight(mode) + fight_section("calm", "one.wav", "loop = false") +
                          fight_section("win", "ramp.wav", "change_at = 'end'"));
            static_cast<void>(context.render(bar));
            CHECK(context.play("win") == RKAU_OK);
            static_cast<void>(context.render(bar - (updates * 480)));
            CHECK(context.play("calm") == RKAU_OK);
            context.update();
            CHECK(all_are(context.render(updates * 480), 0.25F));
            CHECK(peak(context.render(2 * length)) == 0.0F);
        }
    }
}

TEST_CASE("the next section follows in time after a change that the game took back") {
    for (const std::string_view mode : rakit::test::load_modes) {
        for (const std::size_t updates : {1U, 2U, 3U, 10U}) {
            MusicContext context;
            add_files(context);
            context.start(fight(mode) + fight_section("calm", "one.wav", "next = 'win'") +
                          fight_section("battle", "two.wav", "change_at = 'end'") +
                          fight_section("win", "ramp.wav"));
            static_cast<void>(context.render(bar));
            CHECK(context.play("battle") == RKAU_OK);
            static_cast<void>(context.render(bar - (updates * 480)));
            CHECK(context.play("calm") == RKAU_OK);
            // A stream needs one more update for its first read.
            context.update();
            context.update();
            CHECK(all_are(context.render(updates * 480), 0.25F));
            CHECK(max_difference(context.render(480), ramp_from(0, 480)) < tolerance);
        }
    }
}

TEST_CASE("a section that plays once does not play again while the music before it fades") {
    MusicContext context;
    add_files(context);
    context.start(
        fight("decoded") +
        fight_section("calm", "one.wav", "loop = false\nchange_at = 'now'\nfade_out = 0") +
        fight_section("battle", "two.wav", "change_at = 'now'\nfade_out = 3"));
    CHECK(context.play("battle") == RKAU_OK);
    context.update();
    // "battle" starts, and the game does not know it.
    std::vector<float> block(960);
    CHECK(rkau_context_render(context.get(), block.data(), 480) == RKAU_OK);
    for (int frame = 0; frame < 10; ++frame) {
        CHECK(context.play("calm") == RKAU_OK);
        static_cast<void>(context.render(480));
    }
    static_cast<void>(context.render(length));
    // Only the fade is left.
    CHECK(peak(context.render(480)) < 0.4F);
    static_cast<void>(context.render(3 * length));
    CHECK(voice_count(context) == 0);
}

TEST_CASE("a section waits for the streams that still read for a change that did not come") {
    MusicContext context([](rkau_context_desc& desc) { desc.max_streams = 2; });
    add_files(context);
    context.start(sections("stream", "bar"));
    static_cast<void>(context.render(960));
    context.host.streams.set_mode(MemoryStreams::Mode::deferred);
    CHECK(context.play("battle") == RKAU_OK);
    static_cast<void>(context.late_frame());
    CHECK(context.play() == RKAU_OK);
    static_cast<void>(context.late_frame());
    // The stream of "battle" closes after its read.
    CHECK(context.play("win") == RKAU_OK);
    static_cast<void>(context.late_frame());
    CHECK(context.play("win") == RKAU_OK);
    context.settle();
    // Five game frames went by.
    CHECK(all_are(context.render(bar - 2400), 0.25F));
    CHECK(max_difference(context.render(bar), ramp_from(0, bar)) < tolerance);
    CHECK(voice_count(context) == 1);
}

TEST_CASE("a call with no room does not hold back the next section") {
    MusicContext context([](rkau_context_desc& desc) { desc.max_streams = 2; });
    add_files(context);
    context.start(fight("stream") + fight_section("calm", "one.wav", "next = 'win'") +
                  fight_section("win", "ramp.wav") +
                  "[music.fight.sections.huge]\nbars = 2\nlayers = [{ sound = 'one.wav' }, "
                  "{ sound = 'two.wav' }, { sound = 'ramp.wav' }]\n");
    const std::size_t opens = context.host.streams.opens();
    for (std::size_t frame = 0; frame < length; frame += 480) {
        CHECK(context.play("huge") == RKAU_ERROR_POOL_FULL);
        CHECK(all_are(context.render(480), 0.25F));
    }
    CHECK(max_difference(context.render(480), ramp_from(0, 480)) < tolerance);
    CHECK(context.host.streams.opens() <= opens + 1);
}

TEST_CASE("a reload that removes the section that waits for room lets the next one follow") {
    MusicContext context([](rkau_context_desc& desc) { desc.max_streams = 2; });
    add_files(context);
    const std::string fades = "change_at = 'now'\nfade_out = 0.5\n";
    const std::string kept = fight("stream") + fight_section("calm", "one.wav", fades) +
                             fight_section("battle", "two.wav", fades + "next = 'win'") +
                             fight_section("win", "ramp.wav");
    context.start(kept + fight_section("late", "one.wav", fades));
    static_cast<void>(context.render(960));
    CHECK(context.play("battle") == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(960));
    // "calm" fades out, and holds the second stream.
    CHECK(voice_count(context) == 2);
    CHECK(context.play("late") == RKAU_OK);
    CHECK(context.change("events.toml", kept) == RKAU_OK);
    static_cast<void>(context.render(length - 960));
    CHECK(max_difference(context.render(480), ramp_from(0, 480)) < tolerance);
}

TEST_CASE("the music goes back when a full command queue holds the call of the game") {
    MusicContext context([](rkau_context_desc& desc) { desc.max_commands = 1; });
    add_files(context);
    CHECK(context.load(sections("decoded", "beat")) == RKAU_OK);
    CHECK(context.play() == RKAU_OK);
    static_cast<void>(context.render(4800));
    CHECK(context.play("battle") == RKAU_OK);
    static_cast<void>(context.render(4800));
    // This command fills the queue, and "battle" starts before the next one.
    CHECK(rkau_context_set_mono(context.get(), 1) == RKAU_OK);
    CHECK(context.play("calm") == RKAU_OK);
    context.update();
    std::vector<float> block(std::size_t{beat} * 2);
    CHECK(rkau_context_render(context.get(), block.data(), beat) == RKAU_OK);
    CHECK(block.back() == 0.5F);
    static_cast<void>(context.render(length));
    CHECK(all_are(context.render(length), 0.25F));
    CHECK(voice_count(context) == 1);
}

TEST_CASE("the music does not go back after a stop") {
    for (const bool stops_bus : {false, true}) {
        MusicContext context([](rkau_context_desc& desc) { desc.max_commands = 1; });
        add_files(context);
        CHECK(context.load(sections("decoded", "beat")) == RKAU_OK);
        CHECK(context.play() == RKAU_OK);
        static_cast<void>(context.render(4800));
        CHECK(context.play("battle") == RKAU_OK);
        static_cast<void>(context.render(4800));
        // This command fills the queue, and "battle" starts before the next one.
        CHECK(rkau_context_set_mono(context.get(), 1) == RKAU_OK);
        CHECK(context.play("calm") == RKAU_OK);
        context.update();
        std::vector<float> block(std::size_t{beat} * 2);
        CHECK(rkau_context_render(context.get(), block.data(), beat) == RKAU_OK);
        CHECK(block.back() == 0.5F);
        CHECK((stops_bus ? rkau_bus_stop_all(context.get(), find_bus(context, "master"), 0.0F)
                         : rkau_music_stop(context.get(), 0.0F)) == RKAU_OK);
        static_cast<void>(context.render(4800));
        CHECK(peak(context.render(length)) == 0.0F);
        CHECK(voice_count(context) == 0);
    }
}

TEST_CASE("a section that the game stops and plays again before its start plays") {
    for (const std::uint32_t max_commands : {1U, 64U}) {
        MusicContext context([&](rkau_context_desc& desc) { desc.max_commands = max_commands; });
        add_files(context);
        CHECK(context.load(sections("decoded", "beat")) == RKAU_OK);
        CHECK(context.play() == RKAU_OK);
        context.update();
        CHECK(rkau_music_stop(context.get(), 0.0F) == RKAU_OK);
        CHECK(context.play() == RKAU_OK);
        static_cast<void>(context.render(length));
        CHECK(all_are(context.render(length), 0.25F));
        CHECK(voice_count(context) == 1);
    }
}

TEST_CASE("the next section follows when the game asks for the first one in each frame") {
    MusicContext context;
    add_files(context);
    context.start(fight("stream") + fight_section("calm", "one.wav", "next = 'win'") +
                  fight_section("win", "ramp.wav"));
    static_cast<void>(context.render(480));
    const std::size_t opens = context.host.streams.opens();
    for (std::size_t played = 480; played < length; played += 480) {
        CHECK(context.play() == RKAU_OK);
        CHECK(all_are(context.render(480), 0.25F));
    }
    CHECK(context.host.streams.opens() == opens);
    CHECK(max_difference(context.render(480), ramp_from(0, 480)) < tolerance);
}

TEST_CASE("a call for the next section that the game takes back leaves it at the end") {
    for (const std::string_view mode : rakit::test::load_modes) {
        MusicContext context;
        add_files(context);
        context.start(fight(mode) + fight_section("calm", "one.wav", "next = 'win'") +
                      fight_section("win", "ramp.wav"));
        static_cast<void>(context.render(960));
        CHECK(context.play("win") == RKAU_OK);
        static_cast<void>(context.render(960));
        CHECK(context.play("calm") == RKAU_OK);
        CHECK(all_are(context.render(length - 1920), 0.25F));
        CHECK(max_difference(context.render(480), ramp_from(0, 480)) < tolerance);
    }
}

TEST_CASE("a next section with broken files does not hold back the one of a later section") {
    MusicContext context;
    add_files(context);
    context.add("bad.wav", "not a sound");
    context.start(fight("stream") + fight_section("calm", "one.wav", "next = 'bad'") +
                  fight_section("bad", "bad.wav") +
                  fight_section("battle", "two.wav", "next = 'win'\nchange_at = 'now'") +
                  fight_section("win", "ramp.wav"));
    static_cast<void>(context.render(4800));
    CHECK(context.play("battle") == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(length));
    CHECK(max_difference(context.render(480), ramp_from(0, 480)) < tolerance);
}

TEST_CASE("music whose files broke holds back no section") {
    MusicContext context;
    add_files(context);
    context.start(fight("stream") + fight_section("calm", "one.wav") +
                  "[music.town]\nbpm = 60\nload = 'decoded'\n[music.town.sections.day]\nbars = 1\n"
                  "change_at = 'end'\nlayers = [{ sound = 'ramp.wav' }]\n");
    context.host.streams.fail_reads(true);
    static_cast<void>(context.render(2 * length));
    CHECK(voice_count(context) == 0);
    CHECK(play_town(context) == RKAU_OK);
    context.settle();
    CHECK(max_difference(context.render(480), ramp_from(0, 480)) < tolerance);
}

TEST_CASE("a section with a high sample rate starts at the exact place after the line") {
    std::vector<double> samples(100000);
    for (std::size_t frame = 0; frame < samples.size(); ++frame) {
        samples[frame] = static_cast<double>(frame + 1) * 1e-5;
    }
    const std::string high = make_wav(
        WavSpec{
            .encoding = WavEncoding::float32,
            .channel_count = 1,
            .sample_rate = 192000,
        },
        samples);
    for (const std::string_view mode : rakit::test::load_modes) {
        // Each beat has another part of an output frame before it.
        for (std::size_t beats = 1; beats < 5; ++beats) {
            MusicContext context;
            context.add("high.wav", high);
            context.add("slow.wav", constant_wav(0.0, 44100, 44100));
            context.start("[music.fight]\nbpm = 133\n" + load_key(mode) +
                          fight_section("calm", "slow.wav") +
                          fight_section("win", "high.wav", "change_at = 'beat'\nbpm = 300"));
            // The beat in frames of the file, and the first output frame after it.
            const double line = std::floor(static_cast<double>(beats) * 60.0 / 133.0 * 44100.0);
            const double first = std::ceil(line * 48000.0 / 44100.0);
            const auto before = static_cast<std::size_t>(first) - 960;
            static_cast<void>(context.render(before));
            CHECK(context.play("win") == RKAU_OK);
            context.settle();
            const std::vector<float> played = context.render(961);
            CHECK(peak({played.begin(), played.end() - 1}) == 0.0F);
            const double place = ((first / 48000.0) - (line / 44100.0)) * 192000.0;
            CHECK(std::abs(static_cast<double>(played.back()) - ((place + 1.0) * 1e-5)) < 1e-6);
            // A pass of the new section has 76800 output frames.
            CHECK(std::abs(context.render(76800).back() - played.back()) < tolerance);
        }
    }
}

namespace {

// A piece on the bus "music", with a section for each kind of change. "win"
// plays the ramp, and the others 0.25. A reload can change the end of the
// section "beat".
std::string all_changes(std::string_view mode, std::string_view beat_keys = {}) {
    return "[music.fight]\nbpm = 240\nbeats_per_bar = 2\nbus = 'music'\n" + load_key(mode) +
           fight_section("bar", "one.wav", "next = 'end'") +
           fight_section("beat", "one.wav",
                         "change_at = 'beat'\nfade_out = 0\n" + std::string(beat_keys)) +
           fight_section("end", "one.wav", "change_at = 'end'\nloop = false") +
           fight_section("now", "one.wav", "change_at = 'now'\nfade_out = 0.01") +
           fight_section("win", "ramp.wav");
}

// Makes calls in a random order, with the same numbers in each run.
class RandomCalls {
  public:
    RandomCalls(MusicContext& context, std::string_view mode)
        : context_(&context), mode_(mode), bus_(find_bus(context, "music")) {}

    // One call of the game, or none, and then a render call.
    void step() {
        constexpr std::array sections{"bar", "beat", "end", "now", "win"};
        constexpr std::size_t calls = 16;
        const std::size_t call = next(calls);
        if (call < sections.size()) {
            CHECK(context_->play(sections.at(call)) == RKAU_OK);
        } else if (call == sections.size()) {
            const float fade = 0.001F * static_cast<float>(next(9));
            CHECK(rkau_music_stop(context_->get(), fade) == RKAU_OK);
        } else if (call == sections.size() + 1) {
            pause(static_cast<std::uint32_t>(next(2)));
        } else if (call == sections.size() + 2) {
            constexpr std::array keys{"", "loop = false", "next = 'now'"};
            CHECK(context_->change("events.toml", all_changes(mode_, keys.at(next(3)))) == RKAU_OK);
        } else if (call < calls - 4) {
            context_->update(0.01F);
        }
        const auto frames = static_cast<std::uint32_t>(1 + next(samples_.size() / 2));
        CHECK(rkau_context_render(context_->get(), samples_.data(), frames) == RKAU_OK);
    }
    // The last call: plays "win", also right after a stop.
    void play_win(bool stops_first) const {
        pause(0);
        if (stops_first) {
            CHECK(rkau_music_stop(context_->get(), 0.0F) == RKAU_OK);
        }
        CHECK(context_->play("win") == RKAU_OK);
    }

  private:
    void pause(std::uint32_t paused) const {
        CHECK(rkau_bus_set_paused(context_->get(), bus_, paused) == RKAU_OK);
    }
    // A number from 0 to before `count`: the generator minstd_rand.
    std::size_t next(std::size_t count) {
        state_ = state_ * 48271 % 2147483647;
        return state_ % count;
    }

    MusicContext* context_;
    std::string_view mode_;
    rkau_bus_id bus_;
    std::uint64_t state_ = 1;
    std::vector<float> samples_ = std::vector<float>(std::size_t{4096} * 2);
};

// True when `played`, one pass long, has only the ramp of "win", from any
// place on.
bool only_ramp(const std::vector<float>& played) {
    const auto start = std::ranges::min_element(played);
    std::vector<float> pass(start, played.end());
    pass.insert(pass.end(), played.begin(), start);
    return max_difference(pass, ramp_from(0, length)) < tolerance;
}

} // namespace

TEST_CASE("the last call wins after many calls at any time") {
    for (const std::string_view mode : {"decoded", "stream"}) {
        MusicContext context([](rkau_context_desc& desc) {
            desc.max_streams = 3;
            desc.max_commands = 4;
        });
        add_files(context);
        CHECK(context.load_mix("[bus.music]\n") == RKAU_OK);
        CHECK(context.load(all_changes(mode)) == RKAU_OK);
        RandomCalls calls(context, mode);
        for (int step = 0; step < 1200; ++step) {
            calls.step();
            if (step % 40 == 39) {
                calls.play_win(step % 80 == 79);
                // The end of the old section, and the longest fade out.
                static_cast<void>(context.render(2 * length));
                CHECK(voice_count(context) == 1);
                CHECK(only_ramp(context.render(length)));
            }
        }
    }
}
