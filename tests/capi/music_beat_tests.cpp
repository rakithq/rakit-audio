// Tests of the beat that the player hears, through the C API
// (rkau_music_get_beat, rkau_context_set_output_delay).
#include "music_support.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "random.hpp"
#include "reload_support.hpp"
#include "test_host.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::constant_wav;
using rakit::test::fight;
using rakit::test::fight_bar;
using rakit::test::fight_beat;
using rakit::test::fight_length;
using rakit::test::fight_section;
using rakit::test::find_music;
using rakit::test::find_section;
using rakit::test::MusicContext;
using rakit::test::next_random;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t game_frame = 480;

bool is_near(double value, double expected, double most = 1e-6) {
    return std::abs(value - expected) <= most;
}

// A context with a clock of its own. Its device asks for the frames in calls
// of 10 ms, each at its exact time, and the clock starts at one hour.
class BeatContext {
  public:
    BeatContext() : context_([this](rkau_context_desc& desc) { desc.clock = clock(); }) {}

    [[nodiscard]] MusicContext& music() noexcept { return context_; }
    [[nodiscard]] rkau_context* get() const noexcept { return context_.get(); }

    // The time at which the device asks for the output frame `frame`.
    [[nodiscard]] static std::uint64_t time_of(double frame) {
        constexpr double start = 3600.0;
        return static_cast<std::uint64_t>(std::llround((start + (frame / rate)) * 1e9));
    }
    [[nodiscard]] double frame() const { return static_cast<double>(frame_); }

    // One render call of `frames` frames, which comes `late` seconds after its
    // time.
    void render_call(std::uint32_t frames, double late = 0.0) {
        now_ = time_of(frame() + (late * rate));
        output_.assign(std::size_t{frames} * 2, 0.0F);
        CHECK(rkau_context_render(get(), output_.data(), frames) == RKAU_OK);
        frame_ += frames;
    }
    // Renders `frames` frames in calls of 10 ms, with an update after each.
    void render(std::size_t frames) {
        for (; frames > 0; frames -= std::min<std::size_t>(frames, game_frame)) {
            render_call(static_cast<std::uint32_t>(std::min<std::size_t>(frames, game_frame)));
            context_.update(0.01F);
        }
    }
    // Loads the file, and plays the music from the next output frame on.
    void start(std::string_view toml) {
        context_.start(toml);
        music_start_ = frame();
    }

    // The beat at the output frame `frame`, counted from the start of the music.
    [[nodiscard]] rkau_music_beat beat_at(double frame) const {
        rkau_music_beat beat{};
        beat.struct_size = sizeof(beat);
        CHECK(rkau_music_get_beat(get(), time_of(music_start_ + frame), &beat) == RKAU_OK);
        return beat;
    }
    [[nodiscard]] rkau_music_section_id section(std::string_view name) const {
        return find_section(get(), find_music(get(), "fight"), name);
    }

  private:
    [[nodiscard]] rkau_clock clock() {
        return {
            .user_data = this,
            .now = [](void* user_data) { return static_cast<BeatContext*>(user_data)->now_; },
        };
    }

    MusicContext context_;
    std::vector<float> output_;
    std::uint64_t now_ = 0;
    std::uint64_t frame_ = 0;
    double music_start_ = 0.0;
};

std::string two_sections() {
    return fight("decoded") + fight_section("calm", "calm.wav") +
           fight_section("battle", "battle.wav");
}

void add_files(BeatContext& context) {
    context.music().add("calm.wav", constant_wav(0.25, fight_length));
    context.music().add("battle.wav", constant_wav(0.5, fight_length));
}

} // namespace

TEST_CASE("the beat tells the bar, the beat and the time to the nearest beat") {
    BeatContext context;
    add_files(context);
    context.start(two_sections());
    context.render(2 * fight_length);
    struct Row {
        double frame;
        std::uint32_t bar;
        std::uint32_t beat;
        double fraction;
        double seconds;
    };
    constexpr auto beat = static_cast<double>(fight_beat);
    constexpr std::array rows{
        Row{.frame = 0.0, .bar = 1, .beat = 1, .fraction = 0.0, .seconds = 0.0},
        Row{.frame = 0.25 * beat, .bar = 1, .beat = 1, .fraction = 0.25, .seconds = 0.0625},
        Row{.frame = 0.75 * beat, .bar = 1, .beat = 1, .fraction = 0.75, .seconds = -0.0625},
        Row{.frame = 1.0 * beat, .bar = 1, .beat = 2, .fraction = 0.0, .seconds = 0.0},
        Row{.frame = 2.4 * beat, .bar = 2, .beat = 1, .fraction = 0.4, .seconds = 0.1},
        // The last beat before the next pass, and the next pass.
        Row{.frame = 3.96 * beat, .bar = 2, .beat = 2, .fraction = 0.96, .seconds = -0.01},
        Row{.frame = 4.04 * beat, .bar = 1, .beat = 1, .fraction = 0.04, .seconds = 0.01},
        Row{.frame = 7.0 * beat, .bar = 2, .beat = 2, .fraction = 0.0, .seconds = 0.0},
    };
    for (const Row& row : rows) {
        const rkau_music_beat heard = context.beat_at(row.frame + 0.001);
        CHECK(heard.is_playing == 1);
        CHECK(heard.section == context.section("calm"));
        CHECK(heard.next_section == 0);
        CHECK(heard.bar == row.bar);
        CHECK(heard.beat == row.beat);
        CHECK(heard.beats_per_bar == 2);
        CHECK(heard.bpm == 240.0);
        CHECK(is_near(static_cast<double>(heard.beat_fraction), row.fraction, 1e-5));
        CHECK(is_near(heard.seconds_from_beat, row.seconds));
    }
}

TEST_CASE("the beat goes on after the last render call") {
    BeatContext context;
    add_files(context);
    context.start(two_sections());
    context.render(fight_bar);
    const rkau_music_beat heard = context.beat_at(static_cast<double>(fight_bar) + 1200.0);
    CHECK(heard.bar == 2);
    CHECK(is_near(heard.seconds_from_beat, 0.025));
}

TEST_CASE("a context with no clock gives no beat and plays the music") {
    MusicContext context;
    context.add("calm.wav", constant_wav(0.25, fight_length));
    context.start(fight("decoded") + fight_section("calm", "calm.wav"));
    CHECK(context.render(game_frame) == std::vector<float>(game_frame, 0.25F));
    rkau_music_beat beat{};
    beat.struct_size = sizeof(beat);
    beat.bar = 7;
    beat.bpm = 7.0;
    CHECK(rkau_music_get_beat(context.get(), 0, &beat) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(beat.struct_size == sizeof(beat));
    CHECK(beat.bar == 0);
    CHECK(beat.bpm == 0.0);
}

TEST_CASE("the beat checks its arguments") {
    const BeatContext context;
    rkau_music_beat beat{};
    CHECK(rkau_music_get_beat(context.get(), 0, nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_music_get_beat(context.get(), 0, &beat) == RKAU_ERROR_INVALID_STRUCT_SIZE);
    beat.struct_size = sizeof(beat) + 1;
    CHECK(rkau_music_get_beat(context.get(), 0, &beat) == RKAU_ERROR_INVALID_STRUCT_SIZE);
    beat.struct_size = sizeof(beat);
    CHECK(rkau_music_get_beat(nullptr, 0, &beat) == RKAU_ERROR_INVALID_ARGUMENT);
    // Before the first render call, no music plays.
    CHECK(rkau_music_get_beat(context.get(), 0, &beat) == RKAU_OK);
    CHECK(beat.is_playing == 0);
    CHECK(beat.section == 0);
}

TEST_CASE("a context takes a description from before the clock") {
    rakit::test::TestHost host;
    rkau_context_desc desc = host.context_desc();
    desc.struct_size = offsetof(rkau_context_desc, clock);
    // The library must not read it.
    desc.clock.now = [](void*) { return std::uint64_t{0}; };
    rkau_context* context = nullptr;
    REQUIRE(rkau_context_create(&desc, &context) == RKAU_OK);
    rkau_music_beat beat{};
    beat.struct_size = sizeof(beat);
    CHECK(rkau_music_get_beat(context, 0, &beat) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_context_destroy(context) == RKAU_OK);
}

TEST_CASE("the output delay moves the beat") {
    BeatContext context;
    add_files(context);
    context.start(two_sections());
    context.render(fight_length);
    constexpr auto bar = static_cast<double>(fight_bar);
    CHECK(rkau_context_set_output_delay(context.get(), 0.125F) == RKAU_OK);
    // The frame of the bar line comes out 0.125 seconds later.
    CHECK(is_near(context.beat_at(bar).seconds_from_beat, 0.125));
    CHECK(context.beat_at(bar).bar == 1);
    CHECK(is_near(context.beat_at(bar + 6000.001).seconds_from_beat, 0.0));
    CHECK(context.beat_at(bar + 6000.001).bar == 2);
    // The player does not hear the music yet.
    CHECK(context.beat_at(5999.0).is_playing == 0);
    CHECK(context.beat_at(5999.0).section == 0);
    CHECK(context.beat_at(5999.0).next_section == context.section("calm"));
    CHECK(context.beat_at(6001.0).is_playing == 1);
}

TEST_CASE("the output delay is from 0 to 1 second") {
    const BeatContext context;
    CHECK(rkau_context_set_output_delay(context.get(), 0.0F) == RKAU_OK);
    CHECK(rkau_context_set_output_delay(context.get(), 1.0F) == RKAU_OK);
    constexpr float infinity = std::numeric_limits<float>::infinity();
    constexpr float no_number = std::numeric_limits<float>::quiet_NaN();
    for (const float wrong : {-0.001F, 1.001F, infinity, no_number}) {
        CHECK(rkau_context_set_output_delay(context.get(), wrong) == RKAU_ERROR_INVALID_ARGUMENT);
    }
    CHECK(rkau_context_set_output_delay(nullptr, 0.0F) == RKAU_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("the beat counts the delay of the limiter") {
    BeatContext context;
    add_files(context);
    REQUIRE(context.music().load_mix("[bus.master.limiter]\nceiling_db = -1\n") == RKAU_OK);
    context.render(4800);
    context.start(two_sections());
    context.render(fight_bar);
    // The look-ahead of the limiter is 1.5 ms.
    CHECK(is_near(context.beat_at(static_cast<double>(fight_beat)).seconds_from_beat, -0.0015));
}

TEST_CASE("the beat stays right when the render calls come early or late") {
    BeatContext context;
    add_files(context);
    context.start(two_sections());
    // Up to 10 ms early or late, from a fixed list of random numbers. A call
    // never comes before the one before it.
    std::uint32_t random = 12345;
    double last = 0.0;
    double most = 0.0;
    constexpr int calls = 6000;
    for (int call = 0; call < calls; ++call) {
        const double late = 0.01 * next_random(random);
        const double time = std::max((context.frame() / rate) + late, last);
        context.render_call(game_frame, time - (context.frame() / rate));
        last = time;
        if (call >= 200) {
            // The place 2400 frames after a beat is 50 ms after it.
            const double frame = context.frame();
            const double beats = std::floor(frame / static_cast<double>(fight_beat));
            const rkau_music_beat heard =
                context.beat_at((beats * static_cast<double>(fight_beat)) + 2400.0);
            most = std::max(most, std::abs(heard.seconds_from_beat - 0.05));
        }
    }
    CHECK(most < 0.003);
}

TEST_CASE("a device that takes its frames in some calls has the same beat") {
    BeatContext context;
    add_files(context);
    context.start(two_sections());
    // Three calls at one time for 1200 frames.
    for (int count = 0; count < 100; ++count) {
        context.render_call(512);
        context.render_call(512, -512.0 / rate);
        context.render_call(176, -1024.0 / rate);
    }
    CHECK(is_near(context.beat_at(static_cast<double>(9 * fight_beat) + 480.0).seconds_from_beat,
                  0.01));
}

TEST_CASE("the beat is right again after a break of the device") {
    BeatContext context;
    add_files(context);
    context.start(two_sections());
    context.render(fight_bar);
    // No calls for a second: each frame comes one second later from now on.
    for (int count = 0; count < 3; ++count) {
        context.render_call(game_frame, 1.0);
    }
    const double frame = static_cast<double>(fight_bar) + 960.0;
    CHECK(is_near(context.beat_at(frame + rate).seconds_from_beat, 0.02));
}

TEST_CASE("a paused bus holds the beat") {
    BeatContext context;
    add_files(context);
    context.start(two_sections());
    context.render(fight_beat + 4800);
    rkau_bus_id master = 0;
    REQUIRE(rkau_bus_find(context.get(), "master", 6, &master) == RKAU_OK);
    REQUIRE(rkau_bus_set_paused(context.get(), master, 1) == RKAU_OK);
    context.music().update();
    context.render(48000);
    const rkau_music_beat held = context.beat_at(48000.0);
    CHECK(held.is_playing == 0);
    CHECK(held.section == context.section("calm"));
    CHECK(held.bar == 1);
    CHECK(held.beat == 2);
    CHECK(context.beat_at(60000.0).seconds_from_beat == held.seconds_from_beat);
    // The music fades out for the pause, so it moves on for a short time.
    CHECK(held.seconds_from_beat >= 0.1);
    CHECK(held.seconds_from_beat < 0.125);

    // The time before the pause has its beat.
    CHECK(context.beat_at(static_cast<double>(fight_beat) + 480.0).is_playing == 1);
    CHECK(
        is_near(context.beat_at(static_cast<double>(fight_beat) + 480.0).seconds_from_beat, 0.01));

    REQUIRE(rkau_bus_set_paused(context.get(), master, 0) == RKAU_OK);
    context.music().update();
    constexpr double resume = 12000.0 + 4800.0 + 48000.0;
    context.render(4800);
    const rkau_music_beat after = context.beat_at(resume + 480.0);
    CHECK(after.is_playing == 1);
    CHECK(is_near(static_cast<double>(after.beat_fraction),
                  static_cast<double>(held.beat_fraction) + 0.04, 1e-5));
}

TEST_CASE("the player hears the old section up to the change, and then the new tempo") {
    BeatContext context;
    add_files(context);
    CHECK(rkau_context_set_output_delay(context.get(), 0.2F) == RKAU_OK);
    // The battle has 3 beats of 0.4 seconds in each bar.
    context.start(fight("decoded") + fight_section("calm", "calm.wav") +
                  fight_section("battle", "battle.wav", "bpm = 150\nbeats_per_bar = 3\n"));
    constexpr double delay = 9600.0;
    context.render(fight_beat);
    REQUIRE(context.music().play("battle") == RKAU_OK);
    context.music().update();
    CHECK(context.beat_at(static_cast<double>(fight_beat)).next_section ==
          context.section("battle"));
    context.render(fight_beat + 14400);
    constexpr double change = static_cast<double>(fight_bar) + delay;

    const rkau_music_beat before = context.beat_at(change - 480.0);
    CHECK(before.is_playing == 1);
    CHECK(before.section == context.section("calm"));
    CHECK(before.next_section == context.section("battle"));
    CHECK(before.bpm == 240.0);
    CHECK(before.bar == 1);
    CHECK(before.beat == 2);
    CHECK(is_near(before.seconds_from_beat, -0.01));

    const rkau_music_beat after = context.beat_at(change + 480.0);
    CHECK(after.section == context.section("battle"));
    CHECK(after.next_section == 0);
    CHECK(after.bpm == 150.0);
    CHECK(after.beats_per_bar == 3);
    CHECK(after.bar == 1);
    CHECK(after.beat == 1);
    CHECK(is_near(after.seconds_from_beat, 0.01));
    CHECK(is_near(context.beat_at(change + 19200.0 - 480.0).seconds_from_beat, -0.01));
}

TEST_CASE("the section that waits is the next one") {
    BeatContext context;
    add_files(context);
    context.start(two_sections());
    context.render(4800);
    CHECK(context.beat_at(4800.0).next_section == 0);
    REQUIRE(context.music().play("battle") == RKAU_OK);
    CHECK(context.beat_at(4800.0).next_section == context.section("battle"));
    context.music().update();
    CHECK(context.beat_at(4800.0).next_section == context.section("battle"));
    // The game takes it back.
    REQUIRE(context.music().play("calm") == RKAU_OK);
    CHECK(context.beat_at(4800.0).next_section == 0);
    context.music().update();
    CHECK(context.beat_at(4800.0).next_section == 0);
}

// The context keeps the last 32 places where the music changed.
TEST_CASE("the player hears the right section while the music changes often") {
    BeatContext context;
    add_files(context);
    constexpr std::string_view keys = "change_at = 'now'\nfade_out = 0";
    context.start(fight("decoded") + fight_section("calm", "calm.wav", keys) +
                  fight_section("battle", "battle.wav", keys));
    REQUIRE(rkau_context_set_output_delay(context.get(), 1.0F) == RKAU_OK);
    // A change after each 20 ms, from the first 20 ms on.
    constexpr std::size_t changes = 40;
    constexpr std::size_t step = 2UL * game_frame;
    context.render(step);
    for (std::size_t change = 1; change <= changes; ++change) {
        REQUIRE(context.music().play(change % 2 == 0 ? "calm" : "battle") == RKAU_OK);
        context.music().update();
        context.render(step);
    }
    const auto heard_after = [&](std::size_t change) {
        const std::size_t frame = (change * step) + (step / 2) + 48000;
        return context.beat_at(static_cast<double>(frame)).section;
    };
    for (std::size_t change = changes - 31; change <= changes; ++change) {
        CHECK(heard_after(change) == context.section(change % 2 == 0 ? "calm" : "battle"));
    }
    // A place before them counts as the oldest one.
    CHECK(heard_after(2) == context.section("battle"));
}

// The mixer starts the section on the last frame of a render call, so the next
// call has its first frame.
TEST_CASE("the next section stays the next one until the player hears it") {
    BeatContext context;
    add_files(context);
    context.start(two_sections());
    REQUIRE(rkau_context_set_output_delay(context.get(), 0.2F) == RKAU_OK);
    context.render(fight_beat);
    REQUIRE(context.music().play("battle") == RKAU_OK);
    for (std::size_t frame = fight_beat; frame < fight_bar + 9600; frame += game_frame) {
        const rkau_music_beat beat = context.beat_at(static_cast<double>(frame));
        CHECK(beat.section == context.section("calm"));
        CHECK(beat.next_section == context.section("battle"));
        context.render(game_frame);
    }
    const rkau_music_beat changed = context.beat_at(fight_bar + 9601.0);
    CHECK(changed.section == context.section("battle"));
    CHECK(changed.next_section == 0);
}

TEST_CASE("the section of the key next is the next one") {
    BeatContext context;
    add_files(context);
    context.start(fight("decoded") + fight_section("calm", "calm.wav", "next = 'battle'") +
                  fight_section("battle", "battle.wav"));
    context.render(4800);
    CHECK(context.beat_at(4800.0).next_section == context.section("battle"));
    context.render(fight_length);
    CHECK(context.beat_at(static_cast<double>(fight_length)).section == context.section("battle"));
    CHECK(context.beat_at(static_cast<double>(fight_length)).next_section == 0);
}

TEST_CASE("music that stops or ends has no beat") {
    BeatContext context;
    add_files(context);
    context.start(two_sections());
    context.render(fight_beat);
    REQUIRE(rkau_music_stop(context.get(), 1.0F) == RKAU_OK);
    context.music().update();
    context.render(4800);
    const rkau_music_beat stopped = context.beat_at(static_cast<double>(fight_beat) + 480.0);
    CHECK(stopped.is_playing == 0);
    CHECK(stopped.section == 0);
    CHECK(stopped.next_section == 0);
    CHECK(stopped.bar == 0);
    CHECK(stopped.bpm == 0.0);
    CHECK(context.beat_at(static_cast<double>(fight_beat) - 480.0).is_playing == 1);

    BeatContext once;
    add_files(once);
    once.start(fight("decoded") + fight_section("calm", "calm.wav", "loop = false"));
    once.render(fight_length + 4800);
    CHECK(once.beat_at(static_cast<double>(fight_length) - 480.0).is_playing == 1);
    CHECK(once.beat_at(static_cast<double>(fight_length) + 480.0).is_playing == 0);
    CHECK(once.beat_at(static_cast<double>(fight_length) + 480.0).section == 0);
}

TEST_CASE("the beat is right when the files have another sample rate") {
    BeatContext context;
    context.music().add("calm.wav", constant_wav(0.25, 44100, 44100));
    context.start(two_sections().substr(0, two_sections().find("[music.fight.sections.battle]")));
    context.render(3 * fight_length);
    for (int beat = 1; beat < 12; ++beat) {
        const double frame = static_cast<double>(beat) * static_cast<double>(fight_beat);
        CHECK(is_near(context.beat_at(frame + 240.0).seconds_from_beat, 0.005, 1e-5));
    }
}
