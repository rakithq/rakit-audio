// Tests of the changes of the music when the files are late, when the game
// asks again before a change came, and when the bus of the music pauses.
#include "golden_audio.hpp"
#include "mix_context.hpp"
#include "music_support.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "reload_support.hpp"
#include "test_host.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::constant_wav;
using rakit::test::debug_voices;
using rakit::test::fight;
using rakit::test::fight_part;
using rakit::test::find_music;
using rakit::test::load_key;
using rakit::test::max_difference;
using rakit::test::MemoryStreams;
using rakit::test::MusicContext;
using rakit::test::peak;
using rakit::test::ramp_from;
using rakit::test::ramp_wav;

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
    return fight(mode) + fight_part("calm", "one.wav", keys) +
           fight_part("battle", "two.wav", keys) + fight_part("win", "ramp.wav", keys);
}

// A second piece "town" that streams, with the ramp.
std::string town(std::string_view keys) {
    return "[music.town]\nbpm = 60\nload = 'stream'\n[music.town.sections.day]\nbars = 1\n"
           "layers = [{ sound = 'ramp.wav' }]\n" +
           std::string(keys) + "\n";
}

rkau_result play_town(const MusicContext& context) {
    return rkau_music_play(context.get(), find_music(context.get(), "town"), 0);
}

bool all_are(const std::vector<float>& samples, float value) {
    return std::ranges::all_of(samples, [&](float sample) { return sample == value; });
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

namespace {

// A piece on the bus "music", with a section for each kind of change. "win"
// plays the ramp, and the others 0.25.
std::string all_changes(std::string_view mode) {
    return "[music.fight]\nbpm = 240\nbeats_per_bar = 2\nbus = 'music'\n" + load_key(mode) +
           fight_part("bar", "one.wav", "next = 'end'") +
           fight_part("beat", "one.wav", "change_at = 'beat'\nfade_out = 0") +
           fight_part("end", "one.wav", "change_at = 'end'\nloop = false") +
           fight_part("now", "one.wav", "change_at = 'now'\nfade_out = 0.01") +
           fight_part("win", "ramp.wav");
}

// Makes calls in a random order, with the same numbers in each run.
class RandomCalls {
  public:
    explicit RandomCalls(MusicContext& context)
        : context_(&context), bus_(find_bus(context, "music")) {}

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
        } else if (call < calls - 4) {
            context_->update(0.01F);
        }
        const auto frames = static_cast<std::uint32_t>(1 + next(samples_.size() / 2));
        CHECK(rkau_context_render(context_->get(), samples_.data(), frames) == RKAU_OK);
    }
    void pause(std::uint32_t paused) const {
        CHECK(rkau_bus_set_paused(context_->get(), bus_, paused) == RKAU_OK);
    }

  private:
    // A number from 0 to before `count`: the generator minstd_rand.
    std::size_t next(std::size_t count) {
        state_ = state_ * 48271 % 2147483647;
        return state_ % count;
    }

    MusicContext* context_;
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
        RandomCalls calls(context);
        for (int step = 0; step < 1200; ++step) {
            calls.step();
            if (step % 40 == 39) {
                calls.pause(0);
                CHECK(context.play("win") == RKAU_OK);
                // The end of the old section, and the longest fade out.
                static_cast<void>(context.render(2 * length));
                CHECK(voice_count(context) == 1);
                CHECK(only_ramp(context.render(length)));
            }
        }
    }
}
