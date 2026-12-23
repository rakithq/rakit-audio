// Tests of the key `start_at` of an event: a sound that starts on a beat of the
// music.
#include "golden_audio.hpp"
#include "mix_context.hpp"
#include "music_support.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "reload_support.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::all_are;
using rakit::test::constant_wav;
using rakit::test::fight;
using rakit::test::fight_section;
using rakit::test::load_key;
using rakit::test::load_modes;
using rakit::test::max_difference;
using rakit::test::MusicContext;
using rakit::test::ramp_at;
using rakit::test::ramp_from;
using rakit::test::ramp_wav;

namespace {

constexpr float tolerance = 1e-6F;
constexpr std::size_t beat = rakit::test::fight_beat;
constexpr std::size_t bar = rakit::test::fight_bar;
constexpr std::size_t length = rakit::test::fight_length;
// The length of the accent sound.
constexpr std::size_t accent_length = 1000;

// The event "hit" with the key `start_at`.
std::string hit(std::string_view start_at, std::string_view keys = "load = 'decoded'\n") {
    return "[events.hit]\nsounds = ['ramp.wav']\nstart_at = '" + std::string(start_at) + "'\n" +
           std::string(keys);
}

// A context with a piece of silence with two sections, and the event "hit".
class AccentContext : public MusicContext {
  public:
    explicit AccentContext(const std::function<void(rkau_context_desc&)>& prepare =
                               [](rkau_context_desc&) {})
        : MusicContext(prepare) {
        add("silence.wav", constant_wav(0.0, length));
        add("ramp.wav", ramp_wav(accent_length));
    }
    void load_hit(const std::string& event) {
        CHECK(load(fight("decoded") + fight_section("calm", "silence.wav") +
                   fight_section("battle", "silence.wav") + event) == RKAU_OK);
    }
};

// Only the accent sound, from the frame `start` on.
std::vector<float> accent(std::size_t frames, std::size_t start) {
    std::vector<float> samples(frames);
    for (std::size_t frame = start; frame < start + accent_length; ++frame) {
        samples.at(frame) = ramp_at(frame - start);
    }
    return samples;
}

} // namespace

TEST_CASE("a sound starts on the exact frame that its start_at tells") {
    // The game plays the event after `call` frames of the music, and the sound
    // starts at `frame`.
    const auto check = [](std::string_view start_at, std::size_t call, std::size_t frame) {
        for (const std::string_view mode : load_modes) {
            AccentContext context;
            context.load_hit(hit(start_at, load_key(mode)));
            CHECK(context.play() == RKAU_OK);
            context.settle();
            static_cast<void>(context.render(call));
            CHECK(context.play_event("hit") != 0);
            context.settle();
            CHECK(max_difference(context.render(length), accent(length, frame - call)) < tolerance);
        }
    };
    check("now", 960, 960);
    check("quarter_beat", 960, beat / 4);
    check("quarter_beat", 3360, beat / 2);
    check("half_beat", 960, beat / 2);
    check("half_beat", 6240, beat);
    check("beat", 960, beat);
    check("beat", bar + 960, bar + beat);
    check("bar", 960, bar);
    // Over the end of a pass.
    check("quarter_beat", length - 960, length);
    check("bar", length - 960, length);
    // A call that comes on a line.
    check("bar", bar, bar);
    check("quarter_beat", 3 * beat / 4, 3 * beat / 4);
}

TEST_CASE("a sound with no start_at starts at once") {
    AccentContext context;
    context.load_hit("[events.hit]\nsounds = ['ramp.wav']\nload = 'decoded'\n");
    CHECK(context.play() == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(960));
    CHECK(context.play_event("hit") != 0);
    context.settle();
    CHECK(max_difference(context.render(length), accent(length, 0)) < tolerance);
}

TEST_CASE("a sound on the beat starts at once with no music") {
    AccentContext context;
    context.load_hit(hit("bar"));
    CHECK(context.play_event("hit") != 0);
    context.settle();
    CHECK(max_difference(context.render(length), accent(length, 0)) < tolerance);
}

TEST_CASE("a sound that waits starts at once when the music stops") {
    AccentContext context;
    context.load_hit(hit("bar"));
    CHECK(context.play() == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(960));
    CHECK(context.play_event("hit") != 0);
    context.settle();
    static_cast<void>(context.render(960));
    CHECK(rkau_music_stop(context.get(), 1.0F) == RKAU_OK);
    context.update();
    CHECK(max_difference(context.render(length), accent(length, 0)) < tolerance);
}

TEST_CASE("a sound that waits starts with the next section of the music") {
    // The section changes after `call` frames at `change`, and the sound waits
    // for a bar.
    const auto check = [](std::string_view change_at, std::size_t call, std::size_t change) {
        AccentContext context;
        CHECK(context.load(fight("decoded") + fight_section("calm", "silence.wav") +
                           fight_section("battle", "silence.wav",
                                         "change_at = '" + std::string(change_at) + "'") +
                           hit("bar")) == RKAU_OK);
        CHECK(context.play() == RKAU_OK);
        context.settle();
        static_cast<void>(context.render(call));
        CHECK(context.play_event("hit") != 0);
        CHECK(context.play("battle") == RKAU_OK);
        context.settle();
        CHECK(max_difference(context.render(length), accent(length, change - call)) < tolerance);
    };
    check("now", 960, 960);
    check("beat", 960, beat);
    check("bar", 960, bar);
    check("end", bar + 960, length);
}

TEST_CASE("a sound and a new section start on the same frame at each sample rate") {
    // The first frame with sound, when only the event or only the new section
    // makes one.
    const auto first_sound = [](std::uint32_t rate, bool from_event) {
        AccentContext context;
        context.add("music.wav", constant_wav(0.0, length, rate));
        context.add("next.wav", constant_wav(from_event ? 0.0 : 0.5, length, rate));
        context.add("tone.wav", constant_wav(0.5, length));
        CHECK(context.load("[music.fight]\nbpm = 120\nload = 'decoded'\n" +
                           fight_section("calm", "music.wav") +
                           fight_section("battle", "next.wav", "change_at = 'beat'") +
                           "[events.hit]\nsounds = ['tone.wav']\nstart_at = 'beat'\n") == RKAU_OK);
        CHECK(context.play() == RKAU_OK);
        context.settle();
        static_cast<void>(context.render(960));
        CHECK(context.play("battle") == RKAU_OK);
        if (from_event) {
            CHECK(context.play_event("hit") != 0);
        }
        context.settle();
        const std::vector<float> played = context.render(length);
        const auto first =
            std::ranges::find_if(played, [](float sample) { return sample != 0.0F; });
        return first - played.begin();
    };
    CHECK(first_sound(48000, true) == 24000 - 960);
    for (const std::uint32_t rate : {16000U, 22050U, 44100U, 48000U, 96000U}) {
        CHECK(first_sound(rate, true) == first_sound(rate, false));
    }
}

TEST_CASE("a sound that waits for a bar uses the bars of the new section after a change") {
    AccentContext context;
    CHECK(context.load(fight("decoded") + fight_section("calm", "silence.wav") +
                       fight_section("battle", "silence.wav", "change_at = 'beat'") + hit("bar")) ==
          RKAU_OK);
    CHECK(context.play() == RKAU_OK);
    context.settle();
    CHECK(context.play("battle") == RKAU_OK);
    static_cast<void>(context.render(480));
    context.settle();
    static_cast<void>(context.render(beat + 480));
    CHECK(context.play_event("hit") != 0);
    context.settle();
    CHECK(max_difference(context.render(length), accent(length, bar - 960)) < tolerance);
}

TEST_CASE("a sound that waits can stop, and then it makes no sound") {
    AccentContext context;
    context.load_hit(hit("bar"));
    CHECK(context.play() == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(960));
    const rkau_instance instance = context.play_event("hit");
    context.settle();
    static_cast<void>(context.render(960));
    CHECK(rkau_instance_stop(context.get(), instance, 1.0F) == RKAU_OK);
    context.update();
    CHECK(all_are(context.render(length), 0.0F));
    rkau_instance_state state = RKAU_INSTANCE_STATE_PLAYING;
    CHECK(rkau_instance_get_state(context.get(), instance, &state) == RKAU_OK);
    CHECK(state == RKAU_INSTANCE_STATE_ENDED);
}

TEST_CASE("a sound that waits in a pause starts on the first line after the pause") {
    AccentContext context;
    context.load_hit(hit("beat"));
    CHECK(context.play() == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(960));
    const rkau_instance instance = context.play_event("hit");
    context.settle();
    static_cast<void>(context.render(960));
    CHECK(rkau_instance_set_paused(context.get(), instance, 1) == RKAU_OK);
    context.update();
    // Two beats come in the pause.
    CHECK(all_are(context.render(2 * beat), 0.0F));
    CHECK(rkau_instance_set_paused(context.get(), instance, 0) == RKAU_OK);
    context.settle();
    CHECK(max_difference(context.render(length), accent(length, beat - 1920)) < tolerance);
}

TEST_CASE("a sound waits in a pause of the music, and one on another bus does not") {
    const auto check = [](std::string_view bus, bool waits) {
        AccentContext context;
        CHECK(context.load_mix("[bus.game]\n[bus.menu]\n") == RKAU_OK);
        CHECK(context.load(
                  fight("decoded", "bus = 'game'\n") + fight_section("calm", "silence.wav") +
                  hit("beat", "load = 'decoded'\nbus = '" + std::string(bus) + "'\n")) == RKAU_OK);
        CHECK(context.play() == RKAU_OK);
        context.settle();
        static_cast<void>(context.render(960));
        rkau_bus_id game = 0;
        CHECK(rkau_bus_find(context.get(), "game", 4, &game) == RKAU_OK);
        CHECK(rkau_bus_set_paused(context.get(), game, 1) == RKAU_OK);
        context.update();
        static_cast<void>(context.render(960));
        CHECK(context.play_event("hit") != 0);
        context.settle();
        const std::vector<float> paused = context.render(length);
        if (!waits) {
            CHECK(max_difference(paused, accent(length, 0)) < tolerance);
            return;
        }
        CHECK(all_are(paused, 0.0F));
        CHECK(rkau_bus_set_paused(context.get(), game, 0) == RKAU_OK);
        context.settle();
        // The music played 5 ms more in the ramp of the pause.
        CHECK(max_difference(context.render(length), accent(length, beat - 960 - 240)) < tolerance);
    };
    check("game", true);
    check("menu", false);
}

TEST_CASE("a sound that waits counts for the instance limit") {
    AccentContext context;
    context.load_hit(hit("bar", "load = 'decoded'\nmax_instances = 1\n"));
    CHECK(context.play() == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(960));
    CHECK(context.play_event("hit") != 0);
    rkau_event_id event = 0;
    CHECK(rkau_event_find(context.get(), "hit", 3, &event) == RKAU_OK);
    CHECK(rkau_event_play(context.get(), event, nullptr) == RKAU_ERROR_INSTANCE_LIMIT);
    context.settle();
    CHECK(rkau_event_play(context.get(), event, nullptr) == RKAU_ERROR_INSTANCE_LIMIT);
    CHECK(max_difference(context.render(length), accent(length, bar - 960)) < tolerance);
}

TEST_CASE("a sound that waits does not duck the other sounds before its start") {
    AccentContext context;
    CHECK(context.load_mix("[bus.sfx]\n[bus.voice]\n[[ducking]]\nwhen = 'voice'\n"
                           "target = 'sfx'\namount_db = 12\nattack_ms = 10\n") == RKAU_OK);
    context.add("one.wav", constant_wav(0.25, length));
    context.add("quiet.wav", constant_wav(0.0, length));
    CHECK(context.load("[events.tone]\nsounds = ['one.wav']\nloop = true\nbus = 'sfx'\n" +
                       fight("decoded") + fight_section("calm", "silence.wav") +
                       "[events.hit]\nsounds = ['quiet.wav']\nbus = 'voice'\nstart_at = 'bar'\n") ==
          RKAU_OK);
    CHECK(context.play_event("tone") != 0);
    CHECK(context.play() == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(960));
    CHECK(context.play_event("hit") != 0);
    context.settle();
    CHECK(all_are(context.render(bar - 960), 0.25F));
    static_cast<void>(context.render(960));
    CHECK(context.render(480).back() < 0.07F);
}

TEST_CASE("a sound that waits with no voice starts on the beat when it gets one") {
    // One voice for the music, and one that the loud sound has at first.
    AccentContext context{[](rkau_context_desc& desc) { desc.max_voices = 2; }};
    context.add("quiet.wav", constant_wav(0.0, length));
    context.load_hit(hit("bar") + "[events.loud]\nsounds = ['quiet.wav']\npriority = 200\n");
    CHECK(context.play() == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(960));
    const rkau_instance loud = context.play_event("loud");
    const rkau_instance instance = context.play_event("hit");
    context.settle();
    static_cast<void>(context.render(960));
    rkau_instance_state state = RKAU_INSTANCE_STATE_PLAYING;
    CHECK(rkau_instance_get_state(context.get(), instance, &state) == RKAU_OK);
    CHECK(state == RKAU_INSTANCE_STATE_VIRTUAL);
    CHECK(rkau_instance_stop(context.get(), loud, 0.0F) == RKAU_OK);
    context.settle();
    CHECK(max_difference(context.render(length), accent(length, bar - 1920)) < tolerance);
}

TEST_CASE("the fade in of a sound that waits starts on the beat") {
    AccentContext context;
    context.add("tone.wav", constant_wav(0.5, length));
    context.load_hit("[events.hit]\nsounds = ['tone.wav']\nstart_at = 'bar'\nfade_in = 0.1\n");
    CHECK(context.play() == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(960));
    CHECK(context.play_event("hit") != 0);
    context.settle();
    CHECK(all_are(context.render(bar - 960), 0.0F));
    constexpr std::size_t fade = 4800;
    const std::vector<float> played = context.render(fade);
    std::vector<float> expected(fade);
    for (std::size_t frame = 0; frame < fade; ++frame) {
        expected[frame] = 0.5F * static_cast<float>(frame) / static_cast<float>(fade);
    }
    CHECK(max_difference(played, expected) < 1e-3F);
}

TEST_CASE("a stop right after the start on the beat fades the sound out") {
    AccentContext context;
    context.add("tone.wav", constant_wav(0.5, 2 * length));
    context.load_hit("[events.hit]\nsounds = ['tone.wav']\nload = 'decoded'\nstart_at = 'bar'\n"
                     "fade_in = 0.01\n");
    CHECK(context.play() == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(960));
    const rkau_instance instance = context.play_event("hit");
    context.settle();
    // The fade in ends with this block, and its update is the first one after
    // the start.
    static_cast<void>(context.render(bar - 960));
    static_cast<void>(context.render(480));
    CHECK(rkau_instance_stop(context.get(), instance, 1.0F) == RKAU_OK);
    context.update();
    const std::vector<float> played = context.render(24000);
    CHECK(played.front() > 0.45F);
    CHECK(played.back() > 0.24F);
    CHECK(played.back() < 0.26F);
}

TEST_CASE("a sound that waits for its fade in takes no voice from another sound") {
    // One voice for the music, and one that the quiet tone has.
    AccentContext context{[](rkau_context_desc& desc) { desc.max_voices = 2; }};
    context.add("tone.wav", constant_wav(0.5, length));
    context.load_hit(hit("bar", "fade_in = 1\n") +
                     "[events.quiet]\nsounds = ['tone.wav']\nloop = true\nvolume_db = -18\n");
    CHECK(context.play() == RKAU_OK);
    CHECK(context.play_event("quiet") != 0);
    context.settle();
    static_cast<void>(context.render(960));
    CHECK(context.play_event("hit") != 0);
    context.settle();
    // In the wait, and for some time after the line, the tone is louder.
    const std::vector<float> played = context.render(bar + 960);
    CHECK(played.front() > 0.0F);
    CHECK(all_are(played, played.front()));
}

TEST_CASE("a sound that waits with no voice plays on from the beat with no sound") {
    AccentContext context{[](rkau_context_desc& desc) { desc.max_voices = 2; }};
    context.add("quiet.wav", constant_wav(0.0, length));
    context.load_hit(hit("beat") + "[events.loud]\nsounds = ['quiet.wav']\npriority = 200\n");
    CHECK(context.play() == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(960));
    const rkau_instance loud = context.play_event("loud");
    const rkau_instance instance = context.play_event("hit");
    context.settle();
    static_cast<void>(context.render(beat - 960 + 480));
    CHECK(rkau_instance_stop(context.get(), loud, 0.0F) == RKAU_OK);
    context.settle();
    // 480 frames of the sound went by, and then it fades in over 5 ms.
    const std::vector<float> played = context.render(480);
    CHECK(max_difference({played.begin() + 240, played.end()}, ramp_from(480 + 240, 240)) <
          tolerance);
    static_cast<void>(context.render(480));
    rkau_instance_state state = RKAU_INSTANCE_STATE_PLAYING;
    CHECK(rkau_instance_get_state(context.get(), instance, &state) == RKAU_OK);
    CHECK(state == RKAU_INSTANCE_STATE_ENDED);
}

TEST_CASE("a sound starts on the exact frame also when a beat is not a whole number of frames") {
    // The files of the music have 44100 frames per second. A quarter of a beat
    // has 60 * 44100 / 131 / 4 of them, and a line is a whole one.
    constexpr double bpm = 131.0;
    constexpr double music_rate = 44100.0;
    constexpr double quarter = 60.0 * music_rate / bpm / 4.0;
    for (const std::uint32_t line : {1U, 2U, 7U, 13U, 31U, 32U, 45U}) {
        AccentContext context;
        context.add("silence.wav", constant_wav(0.0, 200000, 44100));
        CHECK(context.load("[music.fight]\nbpm = 131\n"
                           "[music.fight.sections.calm]\nbars = 2\n"
                           "layers = [{ sound = 'silence.wav' }]\n" +
                           hit("quarter_beat")) == RKAU_OK);
        CHECK(context.play() == RKAU_OK);
        context.settle();
        // A pass has 32 quarters, and the next one starts at a whole frame too.
        const double pass = std::floor(32.0 * quarter);
        const double music_frame =
            line < 32 ? std::floor(line * quarter) : pass + std::floor((line - 32) * quarter);
        const auto start = static_cast<std::size_t>(std::ceil(music_frame * 48000.0 / music_rate));
        const std::size_t call = ((start / 480) - 5) * 480;
        static_cast<void>(context.render(call));
        CHECK(context.play_event("hit") != 0);
        context.settle();
        CHECK(max_difference(context.render(length), accent(length, start - call)) < tolerance);
    }
}

TEST_CASE("a sound starts on its frame with each size of the render calls") {
    for (const std::uint32_t block : {1U, 7U, 255U, 257U, 4096U, 24000U}) {
        AccentContext context;
        context.load_hit(hit("beat"));
        CHECK(context.play() == RKAU_OK);
        context.settle();
        std::vector<float> samples(std::size_t{block} * 2);
        CHECK(rkau_context_render(context.get(), samples.data(), 1) == RKAU_OK);
        CHECK(context.play_event("hit") != 0);
        context.settle();
        std::vector<float> played;
        while (played.size() < length) {
            CHECK(rkau_context_render(context.get(), samples.data(), block) == RKAU_OK);
            for (std::size_t frame = 0; frame < block; ++frame) {
                played.push_back(samples[frame * 2]);
            }
        }
        CHECK(max_difference(played, accent(played.size(), beat - 1)) < tolerance);
    }
}

TEST_CASE("two sounds that wait for other lines start each on its own") {
    AccentContext context;
    context.load_hit(hit("bar") + "[events.soon]\nsounds = ['ramp.wav']\nload = 'decoded'\n"
                                  "start_at = 'quarter_beat'\n");
    CHECK(context.play() == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(960));
    CHECK(context.play_event("hit") != 0);
    CHECK(context.play_event("soon") != 0);
    context.settle();
    std::vector<float> expected = accent(length, bar - 960);
    const std::vector<float> soon = accent(length, (beat / 4) - 960);
    for (std::size_t frame = 0; frame < length; ++frame) {
        expected[frame] += soon[frame];
    }
    CHECK(max_difference(context.render(length), expected) < tolerance);
}
