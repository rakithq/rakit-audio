// Tests of the changes between the sections of the music: their frame, and
// what the player hears of the two sections.
#include "golden_audio.hpp"
#include "mix_context.hpp"
#include "music_support.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "reload_support.hpp"
#include "test_host.hpp"
#include "wav_bytes.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::constant_wav;
using rakit::test::load_key;
using rakit::test::make_wav;
using rakit::test::max_difference;
using rakit::test::MemoryStreams;
using rakit::test::MusicContext;
using rakit::test::ramp_at;
using rakit::test::ramp_wav;
using rakit::test::WavEncoding;
using rakit::test::WavSpec;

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

namespace {

// The files of the tests of the endings: a section with a ramp whose file has
// 6000 more frames than the section, and one with the constant 0.25.
constexpr std::size_t tail = 6000;

void add_ending_files(MusicContext& context) {
    context.add("ramp.wav", ramp_wav(length + tail));
    context.add("one.wav", constant_wav(0.25, length));
}

// What plays from `first` on: the ramp in a loop up to the end of its pass at
// `change`, and then the constant over the ending of the ramp.
std::vector<float> left_at_end(std::size_t first, std::size_t frames, std::size_t change) {
    std::vector<float> samples(frames);
    for (std::size_t index = 0; index < frames; ++index) {
        const std::size_t frame = first + index;
        const std::size_t after = frame - change;
        samples[index] = frame < change ? ramp_at(frame % length)
                                        : 0.25F + (after < tail ? ramp_at(length + after) : 0.0F);
    }
    return samples;
}

} // namespace

TEST_CASE("the ending of a file plays when the music leaves its section at the end") {
    for (const std::string_view mode : load_modes) {
        for (const std::size_t passes : {1U, 2U}) {
            MusicContext context;
            add_ending_files(context);
            context.start(fight(mode) + part("calm", "ramp.wav") +
                          part("battle", "one.wav", "change_at = 'end'"));
            const std::size_t call = ((passes - 1) * length) + 960;
            static_cast<void>(context.render(call));
            CHECK(context.play("battle") == RKAU_OK);
            context.settle();
            CHECK(max_difference(context.render(2 * length),
                                 left_at_end(call, 2 * length, passes * length)) < tolerance);
        }
    }
}

TEST_CASE("the ending of a stream plays when the call comes right before the end") {
    MusicContext context;
    add_ending_files(context);
    context.start(fight("stream") + part("calm", "ramp.wav") +
                  part("battle", "one.wav", "change_at = 'end'"));
    // The stream has read the next pass at that time.
    static_cast<void>(context.render(length - 480));
    CHECK(context.play("battle") == RKAU_OK);
    context.settle();
    CHECK(max_difference(context.render(length), left_at_end(length - 480, length, length)) <
          tolerance);
}

TEST_CASE("a section that the music leaves before its end plays no ending") {
    for (const std::string_view mode : load_modes) {
        MusicContext context;
        add_ending_files(context);
        context.add("zero.wav", constant_wav(0.0, length));
        context.start(fight(mode) + part("calm", "ramp.wav", "fade_out = 0.1") +
                      part("battle", "zero.wav", "change_at = 'now'"));
        static_cast<void>(context.render(length - 480));
        CHECK(context.play("battle") == RKAU_OK);
        context.settle();
        const std::vector<float> played = context.render(9600);
        for (std::size_t frame = 0; frame < played.size(); ++frame) {
            // The fade goes on in the next pass.
            const float wanted = ramp_at((length - 480 + frame) % length) * fade_at(frame, 4800);
            CHECK(std::abs(played[frame] - wanted) < tolerance);
        }
    }
}

TEST_CASE("the ending of a layer that is shorter than its section is silent") {
    for (const std::string_view mode : load_modes) {
        MusicContext context;
        context.add("short.wav", ramp_wav(length - 5000));
        context.add("ramp.wav", ramp_wav(length + tail));
        context.add("one.wav", constant_wav(0.25, length));
        context.start(fight(mode) +
                      "[music.fight.sections.calm]\nbars = 2\n"
                      "layers = [{ sound = 'short.wav' }, { sound = 'ramp.wav' }]\n" +
                      part("battle", "one.wav", "change_at = 'end'"));
        static_cast<void>(context.render(length + 960));
        CHECK(context.play("battle") == RKAU_OK);
        context.settle();
        std::vector<float> wanted = left_at_end(length + 960, length + tail, 2 * length);
        for (std::size_t frame = 0; frame < length - 5000 - 960; ++frame) {
            wanted[frame] *= 2.0F;
        }
        CHECK(max_difference(context.render(length + tail), wanted) < tolerance);
    }
}

TEST_CASE("the ending of a stream does not need the disk at the change") {
    MusicContext context;
    add_ending_files(context);
    context.start(fight("stream") + part("calm", "ramp.wav") +
                  part("battle", "one.wav", "change_at = 'end'"));
    static_cast<void>(context.render(length - 960));
    CHECK(context.play("battle") == RKAU_OK);
    context.settle();
    context.host.streams.set_mode(MemoryStreams::Mode::deferred);
    std::vector<float> played;
    while (played.size() < 960 + 4800) {
        const std::vector<float> frame = context.late_frame();
        played.insert(played.end(), frame.begin(), frame.end());
    }
    CHECK(max_difference(played, left_at_end(length - 960, played.size(), length)) < tolerance);
}

TEST_CASE("the ending of a stream stays in memory after a load and a change of its file") {
    for (const bool changes : {false, true}) {
        MusicContext context;
        add_ending_files(context);
        CHECK(context.load(fight("stream") + part("calm", "ramp.wav") +
                           part("battle", "one.wav", "change_at = 'end'")) == RKAU_OK);
        CHECK(context.load("[events.other]\nsounds = ['one.wav']\n", "other.toml") == RKAU_OK);
        if (changes) {
            CHECK(context.change("ramp.wav", ramp_wav(length + tail)) == RKAU_OK);
        }
        context.settle();
        CHECK(context.play() == RKAU_OK);
        context.settle();
        static_cast<void>(context.render(length - 480));
        CHECK(context.play("battle") == RKAU_OK);
        context.settle();
        context.host.streams.set_mode(MemoryStreams::Mode::deferred);
        std::vector<float> played = context.late_frame();
        const std::vector<float> after = context.late_frame();
        played.insert(played.end(), after.begin(), after.end());
        CHECK(max_difference(played, left_at_end(length - 480, 960, length)) < tolerance);
    }
}

TEST_CASE("a tone goes on over a change with no step at another sample rate") {
    // 133 beats per minute: the bar line is between two frames of the output.
    constexpr std::uint32_t rate = 44100;
    constexpr std::size_t pass = 19894;
    constexpr double frequency = 441.0;
    const auto tone = [](std::size_t first, std::size_t frames) {
        std::vector<double> samples(frames);
        for (std::size_t frame = 0; frame < frames; ++frame) {
            samples[frame] = 0.5 * std::sin(2.0 * std::numbers::pi * frequency *
                                            static_cast<double>(first + frame) / rate);
        }
        return make_wav(
            WavSpec{
                .encoding = WavEncoding::float32,
                .channel_count = 1,
                .sample_rate = rate,
            },
            samples);
    };
    for (const std::string_view mode : load_modes) {
        MusicContext context;
        context.add("first.wav", tone(0, pass));
        context.add("second.wav", tone(pass, pass));
        context.start("[music.fight]\nbpm = 133\nbeats_per_bar = 1\n" + load_key(mode) +
                      "[music.fight.sections.first]\nbars = 1\n"
                      "layers = [{ sound = 'first.wav' }]\n"
                      "[music.fight.sections.second]\nbars = 1\n"
                      "layers = [{ sound = 'second.wav' }]\nchange_at = 'end'\n");
        static_cast<void>(context.render(480));
        CHECK(context.play("second") == RKAU_OK);
        context.settle();
        const std::vector<float> played = context.render(40000);
        float largest = 0.0F;
        for (std::size_t frame = 0; frame < played.size(); ++frame) {
            const double wanted = 0.5 * std::sin(2.0 * std::numbers::pi * frequency *
                                                 static_cast<double>(frame + 480) / 48000.0);
            largest = std::max(largest, std::abs(played[frame] - static_cast<float>(wanted)));
        }
        // At the change, the resampler does not know the frames of the other
        // file.
        CHECK(largest < 0.02F);
    }
}
