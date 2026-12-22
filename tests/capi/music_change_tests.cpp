// Tests of the changes between the sections of the music: their frame, and
// what the player hears of the two sections.
#include "golden_audio.hpp"
#include "mix_context.hpp"
#include "music_support.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "reload_support.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::constant_wav;
using rakit::test::load_key;
using rakit::test::max_difference;
using rakit::test::MusicContext;
using rakit::test::ramp_at;
using rakit::test::ramp_wav;

namespace {

constexpr float tolerance = 1e-6F;
constexpr std::array<std::string_view, 3> load_modes{"decoded", "compressed", "stream"};

// The frames of a piece of fight(): 2 bars with 2 beats each.
constexpr std::size_t beat = 12000;
constexpr std::size_t bar = 2 * beat;
constexpr std::size_t length = 2 * bar;
// The default fade out of a section.
constexpr std::size_t default_fade = 19200;

std::string fight(std::string_view mode, std::string_view keys = {}) {
    return "[music.fight]\nbpm = 240\nbeats_per_bar = 2\n" + load_key(mode) + std::string(keys);
}

// A section with the sound file `file` and the keys `keys`.
std::string part(std::string_view name, std::string_view file, std::string_view keys = {}) {
    return "[music.fight.sections." + std::string(name) + "]\nbars = 2\nlayers = [{ sound = '" +
           std::string(file) + "' }]\n" + std::string(keys) + "\n";
}

// The volume of a fade out of `fade` frames, `frame` frames after its start.
float fade_at(std::size_t frame, std::size_t fade) {
    return frame < fade ? 1.0F - (static_cast<float>(frame + 1) / static_cast<float>(fade)) : 0.0F;
}

// What plays from `first` frames after the start of the music on: the constant
// 0.25, and from the frame `change` on ramp_wav(length), over the fade out of
// `fade` frames of the constant.
std::vector<float> changed(std::size_t first, std::size_t frames, std::size_t change,
                           std::size_t fade) {
    std::vector<float> samples(frames);
    for (std::size_t index = 0; index < frames; ++index) {
        const std::size_t frame = first + index;
        samples[index] = frame < change ? 0.25F
                                        : (0.25F * fade_at(frame - change, fade)) +
                                              ramp_at((frame - change) % length);
    }
    return samples;
}

} // namespace

TEST_CASE("a section starts on the exact frame that its change_at tells") {
    // The game asks for the section after `call` frames, and it starts at
    // `frame`, over a fade out of `fade` frames.
    const auto check = [](std::string_view change_at, std::size_t call, std::size_t frame,
                          std::size_t fade) {
        for (const std::string_view mode : load_modes) {
            MusicContext context;
            context.add("one.wav", constant_wav(0.25, length));
            context.add("ramp.wav", ramp_wav(length));
            context.start(
                fight(mode) + part("calm", "one.wav") +
                part("battle", "ramp.wav", "change_at = '" + std::string(change_at) + "'"));
            static_cast<void>(context.render(call));
            CHECK(context.play("battle") == RKAU_OK);
            context.settle();
            const std::size_t frames = 2 * length;
            CHECK(max_difference(context.render(frames), changed(call, frames, frame, fade)) <
                  tolerance);
        }
    };
    check("now", 960, 960, default_fade);
    check("beat", 960, beat, default_fade);
    check("beat", bar + 960, bar + beat, default_fade);
    check("bar", 960, bar, default_fade);
    check("bar", length + bar - 960, length + bar, default_fade);
    // The end of the old section: it plays up to there.
    check("bar", bar + 960, length, 0);
    check("end", 960, length, 0);
    check("end", length + 960, 2 * length, 0);
}

TEST_CASE("a section that comes on a bar line starts there") {
    MusicContext context;
    context.add("one.wav", constant_wav(0.25, length));
    context.add("ramp.wav", ramp_wav(length));
    context.start(fight("decoded") + part("calm", "one.wav") + part("battle", "ramp.wav"));
    static_cast<void>(context.render(bar));
    CHECK(context.play("battle") == RKAU_OK);
    context.settle();
    CHECK(max_difference(context.render(length), changed(bar, length, bar, default_fade)) <
          tolerance);
}

TEST_CASE("the change comes at its frame with each size of the render calls") {
    for (const std::uint32_t block : {1U, 7U, 100U, 255U, 257U, 4096U, 48000U}) {
        MusicContext context;
        context.add("one.wav", constant_wav(0.25, length));
        context.add("ramp.wav", ramp_wav(length));
        context.start(fight("decoded") + part("calm", "one.wav") + part("battle", "ramp.wav"));
        CHECK(context.play("battle") == RKAU_OK);
        std::vector<float> played;
        std::vector<float> samples(std::size_t{block} * 2);
        // The first call starts the music, so that the change waits.
        CHECK(rkau_context_render(context.get(), samples.data(), block) == RKAU_OK);
        played.push_back(samples[0]);
        for (std::size_t frame = 1; frame < block; ++frame) {
            played.push_back(samples[frame * 2]);
        }
        context.update();
        while (played.size() < length + 100) {
            CHECK(rkau_context_render(context.get(), samples.data(), block) == RKAU_OK);
            for (std::size_t frame = 0; frame < block; ++frame) {
                played.push_back(samples[frame * 2]);
            }
        }
        // A long call can go over the bar line before the update.
        const std::size_t change = block > bar ? length : bar;
        CHECK(max_difference(played, changed(0, played.size(), change, default_fade)) < tolerance);
    }
}

TEST_CASE("the fades of the two sections come from their keys") {
    MusicContext context;
    context.add("one.wav", constant_wav(0.25, length));
    context.add("two.wav", constant_wav(0.5, length));
    context.start(fight("stream") + part("calm", "one.wav", "fade_out = 0.05\nfade_in = 9") +
                  part("battle", "two.wav", "fade_in = 0.1\nfade_out = 9\nchange_at = 'beat'"));
    // The first section fades in too.
    CHECK(context.render(4800).back() < 0.003F);
    static_cast<void>(context.render(beat - 4800 - 480));
    CHECK(context.play("battle") == RKAU_OK);
    context.settle();
    const std::vector<float> before = context.render(480);
    const std::vector<float> change = context.render(9600);
    // 2400 frames down, and 4800 frames up.
    const float old = before.back();
    CHECK(old > 0.006F);
    CHECK(std::abs(change[1199] - ((old / 2.0F) + 0.125F)) < 0.0002F);
    CHECK(std::abs(change[2399] - 0.25F) < 0.0002F);
    CHECK(std::abs(change[4799] - 0.5F) < 0.0002F);
    CHECK(change[9599] == 0.5F);
}
