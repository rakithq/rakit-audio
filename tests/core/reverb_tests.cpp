// Tests of the reverb module: samples and settings in, samples out.
#include "core/reverb.hpp"
#include "rakit_test.hpp"
#include "tone_measure.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <numbers>
#include <random>
#include <span>
#include <utility>
#include <vector>

using rakit::audio::Reverb;
using rakit::audio::ReverbSettings;
using rakit::test::decibels;

namespace {

constexpr double sample_rate = 48000.0;

// A reverb with its memory, which the tests can look at.
class TestReverb {
  public:
    explicit TestReverb(const ReverbSettings& settings, std::uint32_t channels = 2,
                        double rate = sample_rate)
        : memory(Reverb::memory_size(rate), 99.0F), reverb(settings, rate, channels, memory),
          channel_count(channels) {}

    // Gives the output of `frames`, in blocks of 256 frames.
    std::vector<float> process(std::vector<float> frames) {
        const std::size_t block = std::size_t{256} * channel_count;
        for (std::size_t first = 0; first < frames.size(); first += block) {
            const std::size_t size = std::min(block, frames.size() - first);
            reverb.process(frames.data() + first, static_cast<std::uint32_t>(size / channel_count));
        }
        return frames;
    }

    std::vector<float> silence(std::size_t frames) {
        return process(std::vector<float>(frames * channel_count, 0.0F));
    }

    // The output for one frame of `value` on each channel of `channels`,
    // then silence: `frames` frames in all.
    std::vector<float> impulse(std::size_t frames, const std::vector<std::uint32_t>& channels,
                               float value = 1.0F) {
        std::vector<float> input(frames * channel_count, 0.0F);
        for (std::size_t sample = 0; sample < channel_count && sample < input.size(); ++sample) {
            if (std::ranges::find(channels, static_cast<std::uint32_t>(sample)) != channels.end()) {
                input[sample] = value;
            }
        }
        return process(std::move(input));
    }

    std::vector<float> memory;
    Reverb reverb;
    std::uint32_t channel_count;
};

std::vector<double> channel_of(const std::vector<float>& frames, std::uint32_t channel,
                               std::uint32_t stride = 2) {
    std::vector<double> samples;
    for (std::size_t index = channel; index < frames.size(); index += stride) {
        samples.push_back(static_cast<double>(frames[index]));
    }
    return samples;
}

double energy_of(const std::vector<double>& samples) {
    double energy = 0.0;
    for (const double sample : samples) {
        energy += sample * sample;
    }
    return energy;
}

// The time in which the energy that is left in `samples` falls by 60 dB, from
// its fall from -5 dB to -35 dB (the T30 of ISO 3382).
double decay_time(const std::vector<double>& samples, double rate = sample_rate) {
    std::vector<double> left(samples.size() + 1, 0.0);
    for (std::size_t index = samples.size(); index-- > 0;) {
        left[index] = left[index + 1] + (samples[index] * samples[index]);
    }
    const auto time_at = [&](double level_db) {
        const double limit = left[0] * std::pow(10.0, level_db / 10.0);
        const auto below = std::ranges::find_if(left, [&](double value) { return value <= limit; });
        return static_cast<double>(below - left.begin()) / rate;
    };
    return 2.0 * (time_at(-35.0) - time_at(-5.0));
}

// The part of `samples` near `frequency`: two resonators in a row, each with
// `bandwidth` in Hz.
std::vector<double> band_of(std::vector<double> samples, double frequency, double bandwidth) {
    const double radius = std::exp(-std::numbers::pi * bandwidth / sample_rate);
    const double turn = 2.0 * std::numbers::pi * frequency / sample_rate;
    for (int pass = 0; pass < 2; ++pass) {
        double last = 0.0;
        double before = 0.0;
        for (double& sample : samples) {
            const double out =
                sample + (2.0 * radius * std::cos(turn) * last) - (radius * radius * before);
            before = last;
            last = out;
            sample = out;
        }
    }
    return samples;
}

// The frame of the first sample that is not zero, or the size.
std::size_t first_sound(const std::vector<double>& samples) {
    const auto found = std::ranges::find_if(samples, [](double value) { return value != 0.0; });
    return static_cast<std::size_t>(found - samples.begin());
}

double correlation(const std::vector<double>& left, const std::vector<double>& right) {
    double sum = 0.0;
    for (std::size_t index = 0; index < left.size(); ++index) {
        sum += left[index] * right[index];
    }
    return sum / std::sqrt(energy_of(left) * energy_of(right));
}

std::vector<float> noise(std::size_t samples) {
    // NOLINTNEXTLINE(bugprone-random-generator-seed): each run uses the same noise.
    std::mt19937 random(7);
    std::uniform_real_distribution<float> values(-1.0F, 1.0F);
    std::vector<float> result(samples);
    std::ranges::generate(result, [&] { return values(random); });
    return result;
}

} // namespace

TEST_CASE("reverb impulse response falls by 60 dB in the decay time at each room size") {
    for (const double decay : {0.5, 1.5, 4.0}) {
        for (const double size : {0.0, 0.5, 1.0}) {
            TestReverb reverb({.decay_seconds = decay, .room_size = size, .damping = 0.0});
            const std::vector<float> output =
                reverb.impulse(static_cast<std::size_t>(decay * sample_rate * 1.5), {0, 1});
            for (const std::uint32_t channel : {0U, 1U}) {
                CHECK(std::abs((decay_time(channel_of(output, channel)) / decay) - 1.0) < 0.08);
            }
        }
    }
}

TEST_CASE("reverb decay time does not depend on the sample rate") {
    for (const double rate : {8000.0, 44100.0, 192000.0}) {
        TestReverb reverb({.decay_seconds = 1.0, .room_size = 0.5, .damping = 0.0}, 2, rate);
        const std::vector<float> output =
            reverb.impulse(static_cast<std::size_t>(rate * 1.5), {0, 1});
        CHECK(std::abs(decay_time(channel_of(output, 0), rate) - 1.0) < 0.08);
    }
}

TEST_CASE("reverb damping makes 5 kHz fall faster and keeps the low frequencies") {
    struct Case {
        double damping;
        double high_seconds;
    };
    // The decay at 5 kHz is 1 - 0.9 * damping of the decay time.
    const std::vector<Case> cases = {
        {.damping = 0.0, .high_seconds = 2.0},
        {.damping = 0.5, .high_seconds = 1.1},
        {.damping = 1.0, .high_seconds = 0.2},
    };
    for (const Case& item : cases) {
        TestReverb reverb({.decay_seconds = 2.0, .room_size = 0.3, .damping = item.damping});
        const std::vector<double> response = channel_of(reverb.impulse(144000, {0, 1}), 0);
        CHECK(std::abs((decay_time(band_of(response, 5000.0, 150.0)) / item.high_seconds) - 1.0) <
              0.1);
        CHECK(std::abs((decay_time(band_of(response, 100.0, 10.0)) / 2.0) - 1.0) < 0.15);
    }
}

TEST_CASE("reverb with the most damping keeps the low frequencies of a short tail in a hall") {
    TestReverb reverb({.decay_seconds = 1.0, .room_size = 1.0, .damping = 1.0});
    const std::vector<double> response = channel_of(reverb.impulse(96000, {0, 1}), 0);
    CHECK(decay_time(band_of(response, 100.0, 10.0)) > 0.75);
}

TEST_CASE("reverb damping works at a sample rate with no 5 kHz") {
    constexpr double rate = 8000.0;
    TestReverb reverb({.decay_seconds = 2.0, .room_size = 0.3, .damping = 0.5}, 2, rate);
    const std::vector<double> response = channel_of(reverb.impulse(24000, {0, 1}), 0);
    // band_of() counts in frames at 48 kHz: this is 3600 Hz at 8 kHz, the
    // highest frequency of the damping there.
    constexpr double scale = sample_rate / rate;
    const std::vector<double> band = band_of(response, 3600.0 * scale, 60.0 * scale);
    CHECK(std::abs((decay_time(band, rate) / 1.1) - 1.0) < 0.1);
}

TEST_CASE("reverb room size and pre-delay move the first echo, and no dry sound comes out") {
    const auto first_echo = [](double size, double pre_delay) {
        TestReverb reverb({.room_size = size, .pre_delay_ms = pre_delay});
        return static_cast<double>(first_sound(channel_of(reverb.impulse(48000, {0, 1}), 0))) /
               sample_rate * 1000.0;
    };
    const double small = first_echo(0.0, 0.0);
    const double middle = first_echo(0.5, 0.0);
    const double large = first_echo(1.0, 0.0);
    CHECK(small > 5.0);
    CHECK(small < 10.0);
    CHECK(middle > 18.0);
    CHECK(middle < 25.0);
    CHECK(large > 50.0);
    CHECK(large < 70.0);
    CHECK(std::abs(first_echo(0.0, 200.0) - small - 200.0) < 0.03);
    CHECK(std::abs(first_echo(0.5, 10.0) - middle - 10.0) < 0.03);
}

TEST_CASE("reverb keeps the energy of the sound at each decay time and room size") {
    for (const double decay : {0.1, 1.5, 10.0}) {
        for (const double size : {0.0, 0.5, 1.0}) {
            TestReverb reverb({.decay_seconds = decay, .room_size = size, .damping = 0.0});
            const std::vector<float> output =
                reverb.impulse(static_cast<std::size_t>(decay * sample_rate) + 24000, {0, 1});
            CHECK(std::abs(decibels(std::sqrt(energy_of(channel_of(output, 0))))) < 1.5);
            CHECK(std::abs(decibels(std::sqrt(energy_of(channel_of(output, 1))))) < 1.5);
        }
    }
}

TEST_CASE("reverb output is linear in its input") {
    TestReverb full({});
    TestReverb quarter({});
    const std::vector<float> loud = full.impulse(24000, {0, 1}, 1.0F);
    const std::vector<float> quiet = quarter.impulse(24000, {0, 1}, 0.25F);
    float largest = 0.0F;
    for (std::size_t index = 0; index < loud.size(); ++index) {
        largest = std::max(largest, std::abs((loud[index] * 0.25F) - quiet[index]));
    }
    CHECK(largest < 1e-6F);
}

TEST_CASE("reverb gives different echoes to each side, and the side of a sound comes first") {
    TestReverb reverb({.damping = 0.0});
    const std::vector<float> both = reverb.impulse(96000, {0, 1});
    CHECK(std::abs(correlation(channel_of(both, 0), channel_of(both, 1))) < 0.15);
    TestReverb left_only({.damping = 0.0});
    const std::vector<float> left = left_only.impulse(96000, {0});
    CHECK(first_sound(channel_of(left, 0)) + 480 < first_sound(channel_of(left, 1)));
    CHECK(energy_of(channel_of(left, 1)) > 0.0);
    TestReverb right_only({.damping = 0.0});
    const std::vector<float> right = right_only.impulse(96000, {1});
    CHECK(first_sound(channel_of(right, 1)) + 480 < first_sound(channel_of(right, 0)));
}

TEST_CASE("reverb plays on all surround channels except the center and the low frequency one") {
    for (const std::uint32_t stride : {6U, 8U}) {
        TestReverb reverb({.damping = 0.0}, stride);
        const std::vector<float> output = reverb.impulse(96000, {0, 1});
        std::vector<std::uint32_t> used = {0, 1, 4, 5};
        if (stride == 8) {
            used.insert(used.end(), {6, 7});
        }
        for (const std::uint32_t channel : used) {
            const std::vector<double> samples = channel_of(output, channel, stride);
            CHECK(std::abs(decibels(std::sqrt(energy_of(samples)))) < 1.5);
            for (const std::uint32_t other : used) {
                if (other != channel) {
                    CHECK(std::abs(correlation(samples, channel_of(output, other, stride))) < 0.15);
                }
            }
        }
        for (const std::uint32_t silent : {2U, 3U}) {
            CHECK(energy_of(channel_of(output, silent, stride)) == 0.0);
        }
    }
}

TEST_CASE("reverb hears each surround channel on its side, the center on both, and no low one") {
    const auto sides = [](std::uint32_t channel) {
        TestReverb reverb(ReverbSettings(), 8);
        const std::vector<float> output = reverb.impulse(4800, {channel});
        return std::pair(first_sound(channel_of(output, 0, 8)),
                         first_sound(channel_of(output, 1, 8)));
    };
    const std::size_t left_echo = sides(0).first;
    const std::size_t right_echo = sides(1).second;
    for (const std::uint32_t left : {0U, 4U, 6U}) {
        CHECK(sides(left).first == left_echo);
        CHECK(sides(left).second > right_echo);
    }
    for (const std::uint32_t right : {1U, 5U, 7U}) {
        CHECK(sides(right).second == right_echo);
        CHECK(sides(right).first > left_echo);
    }
    CHECK(sides(2) == std::pair(left_echo, right_echo));
    CHECK(sides(3) == std::pair(std::size_t{4800}, std::size_t{4800}));
    // The sound of the low frequency channel itself does not come out.
    TestReverb low(ReverbSettings(), 6);
    CHECK(energy_of(channel_of(low.impulse(4800, {3}), 3, 6)) == 0.0);
    // The center has the same energy as a sound on the front left alone.
    TestReverb center({.damping = 0.0}, 6);
    TestReverb front({.damping = 0.0}, 6);
    double center_energy = 0.0;
    double front_energy = 0.0;
    for (const float sample : center.impulse(96000, {2})) {
        center_energy += static_cast<double>(sample) * static_cast<double>(sample);
    }
    for (const float sample : front.impulse(96000, {0})) {
        front_energy += static_cast<double>(sample) * static_cast<double>(sample);
    }
    CHECK(std::abs(decibels(std::sqrt(center_energy / front_energy))) < 1.0);
}

TEST_CASE("reverb tail ends in silence and never works on subnormal numbers") {
    // In a long tail, the all-pass filters and the pre-delay are silent long
    // before the lines.
    for (const double decay : {0.1, 1.5, 20.0}) {
        TestReverb reverb({.decay_seconds = decay, .room_size = 1.0, .pre_delay_ms = 200.0});
        CHECK(reverb.reverb.is_silent());
        static_cast<void>(reverb.process(noise(9600)));
        CHECK(!reverb.reverb.is_silent());
        std::size_t blocks = 0;
        bool subnormal = false;
        // 60 dB for each decay time: -180 dB after 3, and a margin.
        const auto most = static_cast<std::size_t>(((decay * 4.0) + 1.0) * sample_rate / 4800.0);
        while (!reverb.reverb.is_silent() && blocks < most) {
            const std::vector<float> output = reverb.silence(4800);
            const auto is_subnormal = [](float value) {
                return std::fpclassify(value) == FP_SUBNORMAL;
            };
            subnormal = subnormal || std::ranges::any_of(output, is_subnormal) ||
                        std::ranges::any_of(reverb.memory, is_subnormal);
            ++blocks;
        }
        CHECK(reverb.reverb.is_silent());
        CHECK(!subnormal);
        // It stays above -120 dB for two decay times.
        CHECK(static_cast<double>(blocks) * 4800.0 / sample_rate > decay * 2.0);
        CHECK(std::ranges::all_of(reverb.memory, [](float value) { return value == 0.0F; }));
        CHECK(std::ranges::all_of(reverb.silence(4800), [](float value) { return value == 0.0F; }));
    }
}

TEST_CASE("reverb starts again after its tail ended, with the same sound") {
    TestReverb reverb({.decay_seconds = 0.2});
    const std::vector<float> first = reverb.impulse(96000, {0, 1});
    CHECK(reverb.reverb.is_silent());
    const std::vector<float> second = reverb.impulse(96000, {0, 1});
    CHECK(energy_of(channel_of(first, 0)) > 0.1);
    float largest = 0.0F;
    for (std::size_t index = 0; index < first.size(); ++index) {
        largest = std::max(largest, std::abs(first[index] - second[index]));
    }
    CHECK(largest < 1e-6F);
}

TEST_CASE("reverb gives the same sound for each block size") {
    const std::vector<float> input = noise(9600);
    TestReverb blocks({});
    TestReverb frames({});
    const std::vector<float> expected = blocks.process(input);
    std::vector<float> output = input;
    for (std::size_t frame = 0; frame < output.size() / 2; ++frame) {
        frames.reverb.process(output.data() + (frame * 2), 1);
    }
    CHECK(output == expected);
}

TEST_CASE("reverb has the sound of its new settings after a change") {
    TestReverb changed({.decay_seconds = 0.5, .damping = 0.9});
    TestReverb fixed({.decay_seconds = 2.0, .damping = 0.1});
    changed.reverb.set_decay_seconds(2.0, 480);
    changed.reverb.set_damping(0.1, 480);
    CHECK(changed.reverb.is_moving());
    static_cast<void>(changed.silence(479));
    CHECK(changed.reverb.is_moving());
    static_cast<void>(changed.silence(1));
    CHECK(!changed.reverb.is_moving());
    static_cast<void>(fixed.silence(480));
    CHECK(changed.impulse(48000, {0, 1}) == fixed.impulse(48000, {0, 1}));
    // And back, exactly.
    changed.reverb.set_damping(0.9, 100);
    changed.reverb.set_decay_seconds(0.5, 100);
    static_cast<void>(changed.silence(std::size_t{48000} * 12));
    CHECK(changed.reverb.is_silent());
    TestReverb first({.decay_seconds = 0.5, .damping = 0.9});
    const std::vector<double> expected = channel_of(first.impulse(24000, {0, 1}), 0);
    const std::vector<double> back = channel_of(changed.impulse(24000, {0, 1}), 0);
    double largest = 0.0;
    for (std::size_t index = 0; index < back.size(); ++index) {
        largest = std::max(largest, std::abs(back[index] - expected[index]));
    }
    CHECK(largest < 1e-6);
}

TEST_CASE("reverb tail that plays falls in the new decay time after a change") {
    TestReverb reverb({.decay_seconds = 4.0, .damping = 0.0});
    static_cast<void>(reverb.impulse(24000, {0, 1}));
    reverb.reverb.set_decay_seconds(1.0, 4800);
    static_cast<void>(reverb.silence(4800));
    const std::vector<float> tail = reverb.silence(96000);
    CHECK(std::abs(decay_time(channel_of(tail, 0)) - 1.0) < 0.1);
}

TEST_CASE("reverb keeps its loudness when its settings change") {
    struct Case {
        double from;
        double to;
        double room_size;
        double damping;
        double new_damping;
        bool plays;
    };
    const std::vector<Case> cases = {
        {
            .from = 20.0,
            .to = 0.1,
            .room_size = 0.0,
            .damping = 0.0,
            .new_damping = 0.0,
            .plays = true,
        },
        {
            .from = 20.0,
            .to = 0.1,
            .room_size = 0.0,
            .damping = 0.0,
            .new_damping = 0.0,
            .plays = false,
        },
        {
            .from = 5.0,
            .to = 0.5,
            .room_size = 0.5,
            .damping = 0.0,
            .new_damping = 0.0,
            .plays = true,
        },
        {
            .from = 0.5,
            .to = 5.0,
            .room_size = 0.5,
            .damping = 0.0,
            .new_damping = 0.0,
            .plays = true,
        },
        // A longer decay damps less.
        {
            .from = 0.5,
            .to = 5.0,
            .room_size = 0.5,
            .damping = 0.5,
            .new_damping = 0.5,
            .plays = true,
        },
        {
            .from = 0.2,
            .to = 10.0,
            .room_size = 1.0,
            .damping = 0.5,
            .new_damping = 0.5,
            .plays = false,
        },
        {
            .from = 5.0,
            .to = 5.0,
            .room_size = 1.0,
            .damping = 1.0,
            .new_damping = 0.0,
            .plays = false,
        },
    };
    for (const Case& test : cases) {
        TestReverb reverb({
            .decay_seconds = test.from,
            .room_size = test.room_size,
            .damping = test.damping,
            .pre_delay_ms = 0.0,
        });
        constexpr std::size_t part = 960;
        // Four seconds, half a second that gives the level, then the parts.
        const std::vector<float> sound = noise(std::size_t{48000} * 2 * 5);
        const auto frames_from = [&](std::size_t first, std::size_t count) {
            const std::span<const float> frames = std::span(sound).subspan(first * 2, count * 2);
            return std::vector<float>(frames.begin(), frames.end());
        };
        static_cast<void>(reverb.process(frames_from(0, 192000)));
        const double before =
            energy_of(channel_of(reverb.process(frames_from(192000, 24000)), 0)) / 24000.0;
        reverb.reverb.set_decay_seconds(test.to, 240);
        reverb.reverb.set_damping(test.new_damping, 240);
        for (std::size_t index = 0; index < 10; ++index) {
            const std::vector<float> input = test.plays ? frames_from(216000 + (index * part), part)
                                                        : std::vector<float>(part * 2, 0.0F);
            const double after =
                energy_of(channel_of(reverb.process(input), 0)) / static_cast<double>(part);
            const double change = 10.0 * std::log10(after / before);
            // With some room: 20 ms of noise is not even, and new echoes with
            // less damping add to the tail.
            CHECK(change < 3.0);
            // The sound that plays does not drop out either.
            CHECK((!test.plays || change > -4.0));
        }
    }
}

TEST_CASE("reverb change of its settings moves in a straight line and does not click") {
    // Two reverbs play the same tone, then one gets a much longer decay. The
    // echoes of the shortest line on the left are the first with the new
    // gains, and the ones of the next line come more than 240 frames later.
    TestReverb changed({.decay_seconds = 0.2, .damping = 0.0});
    TestReverb fixed({.decay_seconds = 0.2, .damping = 0.0});
    std::vector<float> tone(std::size_t{48000} * 2);
    for (std::size_t sample = 0; sample < tone.size(); ++sample) {
        const std::size_t frame = sample / 2;
        tone[sample] = static_cast<float>(
            std::cos(2.0 * std::numbers::pi * 100.0 * static_cast<double>(frame) / sample_rate));
    }
    static_cast<void>(changed.process(tone));
    static_cast<void>(fixed.process(tone));
    changed.reverb.set_decay_seconds(10.0, 240);
    const std::vector<double> after = channel_of(changed.process(tone), 0);
    const std::vector<double> before = channel_of(fixed.process(tone), 0);
    std::vector<double> change(after.size());
    std::ranges::transform(after, before, change.begin(), std::minus<>());
    const std::size_t first = first_sound(change);
    REQUIRE(first + 240 < change.size());
    double largest = 0.0;
    for (const double sample : before) {
        largest = std::max(largest, std::abs(sample));
    }
    double largest_change = 0.0;
    for (std::size_t frame = 0; frame < 240; ++frame) {
        // The part of the move that passed, with some room.
        const double size = std::abs(change[first + frame]);
        CHECK(size < largest * 1.2 * static_cast<double>(frame + 1) / 240.0);
        largest_change = std::max(largest_change, size);
    }
    CHECK(largest_change > largest * 0.1);
}

TEST_CASE("reverb stays stable for loud sounds at the limits of its settings") {
    for (const double rate : {8000.0, 192000.0}) {
        for (const double size : {0.0, 1.0}) {
            TestReverb reverb(
                {.decay_seconds = 20.0, .room_size = size, .damping = 0.0, .pre_delay_ms = 200.0},
                2, rate);
            float peak = 0.0F;
            for (int second = 0; second < 30; ++second) {
                for (const float sample :
                     reverb.process(noise(static_cast<std::size_t>(rate) * 2))) {
                    peak = std::max(peak, std::abs(sample));
                }
            }
            // White noise keeps its energy, with peaks of about 5 times its
            // RMS of 0.58.
            CHECK(peak > 0.5F);
            CHECK(peak < 5.0F);
        }
    }
}

TEST_CASE("reverb drops input that is not a finite number in place of keeping it") {
    for (const float bad :
         {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), 1e30F}) {
        TestReverb reverb({.decay_seconds = 0.2});
        const std::vector<float> output = reverb.impulse(48000, {0, 1}, bad);
        CHECK(std::ranges::all_of(output, [](float value) { return value == 0.0F; }));
        const std::vector<float> after = reverb.impulse(48000, {0, 1});
        CHECK(energy_of(channel_of(after, 0)) > 0.1);
    }
}
