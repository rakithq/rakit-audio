// Tests of the sections that play once: the one that follows with no gap, and
// the end of the music.
#include "golden_audio.hpp"
#include "mix_context.hpp"
#include "music_support.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "reload_support.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::constant_wav;
using rakit::test::debug_voices;
using rakit::test::fight;
using rakit::test::fight_part;
using rakit::test::load_modes;
using rakit::test::max_difference;
using rakit::test::MusicContext;
using rakit::test::peak;
using rakit::test::ramp_at;
using rakit::test::ramp_from;
using rakit::test::ramp_wav;

namespace {

constexpr float tolerance = 1e-6F;
constexpr std::size_t bar = rakit::test::fight_bar;
constexpr std::size_t length = rakit::test::fight_length;

void add_files(MusicContext& context) {
    context.add("ramp.wav", ramp_wav(length));
    context.add("tail.wav", ramp_wav(length + 6000));
    context.add("one.wav", constant_wav(0.25, length));
    context.add("two.wav", constant_wav(0.5, length));
}

// True when all of `samples` are `value`.
bool all_are(const std::vector<float>& samples, float value) {
    return std::ranges::all_of(samples, [&](float sample) { return sample == value; });
}

} // namespace

TEST_CASE("the next section follows with no gap and no fade") {
    for (const std::string_view mode : load_modes) {
        MusicContext context;
        add_files(context);
        context.start(fight(mode) + fight_part("intro", "ramp.wav", "next = 'calm'") +
                      fight_part("calm", "one.wav"));
        std::vector<float> wanted(3 * length, 0.25F);
        for (std::size_t frame = 0; frame < length; ++frame) {
            wanted[frame] = ramp_at(frame);
        }
        CHECK(max_difference(context.render(wanted.size()), wanted) < tolerance);
        CHECK(debug_voices(context).size() == 1);
    }
}

TEST_CASE("sections follow each other in a ring, with their endings") {
    MusicContext context;
    add_files(context);
    context.start(fight("stream") + fight_part("first", "tail.wav", "next = 'second'") +
                  fight_part("second", "one.wav", "next = 'first'"));
    const std::vector<float> played = context.render(6 * length);
    for (std::size_t frame = 0; frame < played.size(); ++frame) {
        const std::size_t place = frame % (2 * length);
        float wanted = place < length ? ramp_at(place) : 0.25F;
        if (place >= length && place < length + 6000) {
            wanted += ramp_at(place);
        }
        CHECK(std::abs(played[frame] - wanted) < tolerance);
    }
}

TEST_CASE("a section with no loop plays once, and the music ends with its ending") {
    for (const std::string_view mode : load_modes) {
        MusicContext context;
        add_files(context);
        context.start(fight(mode) + fight_part("win", "tail.wav", "loop = false"));
        const std::vector<float> played = context.render(length + 6000);
        for (std::size_t frame = 0; frame < played.size(); ++frame) {
            CHECK(std::abs(played[frame] - ramp_at(frame)) < tolerance);
        }
        CHECK(peak(context.render(length)) == 0.0F);
        CHECK(debug_voices(context).empty());
        // It can play again.
        CHECK(context.play() == RKAU_OK);
        context.settle();
        CHECK(std::abs(context.render(480).back() - ramp_at(479)) < tolerance);
    }
}

TEST_CASE("the music starts again while the ending of its last section plays") {
    MusicContext context;
    add_files(context);
    context.start(fight("decoded") + fight_part("win", "tail.wav", "loop = false"));
    static_cast<void>(context.render(length + 960));
    CHECK(context.play() == RKAU_OK);
    context.settle();
    const std::vector<float> played = context.render(480);
    CHECK(std::abs(played.back() - ramp_at(length + 960 + 479) - ramp_at(479)) < tolerance);
}

TEST_CASE("a call of the game goes before the next section") {
    MusicContext context;
    add_files(context);
    context.start(fight("stream") + fight_part("intro", "one.wav", "next = 'calm'") +
                  fight_part("calm", "two.wav") +
                  fight_part("battle", "ramp.wav", "change_at = 'end'"));
    static_cast<void>(context.render(bar));
    CHECK(context.play("battle") == RKAU_OK);
    CHECK(all_are(context.render(length - bar), 0.25F));
    CHECK(max_difference(context.render(480), ramp_from(0, 480)) < tolerance);
}

TEST_CASE("a call for the section that plays keeps its next section") {
    MusicContext context;
    add_files(context);
    context.start(fight("stream") + fight_part("intro", "one.wav", "next = 'calm'") +
                  fight_part("calm", "two.wav") +
                  fight_part("battle", "ramp.wav", "change_at = 'end'"));
    static_cast<void>(context.render(960));
    CHECK(context.play("battle") == RKAU_OK);
    static_cast<void>(context.render(960));
    CHECK(context.play("intro") == RKAU_OK);
    CHECK(all_are(context.render(length - 1920), 0.25F));
    CHECK(all_are(context.render(length), 0.5F));
}

TEST_CASE("a call for the next section starts it when its change_at tells") {
    for (const std::string_view mode : load_modes) {
        MusicContext context;
        add_files(context);
        context.start(fight(mode) + fight_part("intro", "one.wav", "next = 'calm'\nfade_out = 0") +
                      fight_part("calm", "ramp.wav"));
        static_cast<void>(context.render(960));
        CHECK(context.play("calm") == RKAU_OK);
        CHECK(all_are(context.render(bar - 960), 0.25F));
        CHECK(max_difference(context.render(480), ramp_from(0, 480)) < tolerance);
    }
}

TEST_CASE("a next section with only broken files opens them one time") {
    MusicContext context;
    add_files(context);
    context.add("bad.wav", "not a sound");
    context.start(fight("stream") + fight_part("intro", "one.wav", "next = 'calm'") +
                  fight_part("calm", "bad.wav"));
    static_cast<void>(context.render(4800));
    const std::size_t opens = context.host.streams.opens();
    CHECK(all_are(context.render(2 * length), 0.25F));
    CHECK(context.host.streams.opens() == opens);
}

TEST_CASE("the next section waits for free streams") {
    MusicContext context([](rkau_context_desc& desc) { desc.max_streams = 2; });
    add_files(context);
    CHECK(context.load("[events.game]\nsounds = ['two.wav']\nload = 'stream'\nvolume_db = -90\n"
                       "loop = true\n" +
                       fight("stream") + fight_part("intro", "one.wav", "next = 'calm'") +
                       fight_part("calm", "ramp.wav")) == RKAU_OK);
    const rkau_instance game = context.play_event("game");
    context.settle();
    CHECK(context.play() == RKAU_OK);
    context.settle();
    // The first section repeats.
    const std::vector<float> played = context.render(length + bar);
    CHECK(std::abs(played.back() - 0.25F) < 0.0001F);
    CHECK(rkau_instance_stop(context.get(), game, 0.0F) == RKAU_OK);
    // "calm" starts at the end of the second pass.
    CHECK(context.render(bar).back() == 0.25F);
    CHECK(max_difference(context.render(480), ramp_from(0, 480)) < tolerance);
}
