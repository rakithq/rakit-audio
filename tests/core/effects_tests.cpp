// Tests of the built-in effects module: samples and settings in, samples out.
#include "core/effects.hpp"
#include "core/filter_math.hpp"
#include "core/mix_loops.hpp"
#include "rakit_test.hpp"
#include "tone_measure.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

using rakit::audio::Filter;
using rakit::audio::FilterKind;
using rakit::audio::Limiter;
using rakit::audio::LimiterSettings;
using rakit::audio::plain_mix_loops;
using rakit::audio::VoiceFilter;
using rakit::test::butterworth_gain;
using rakit::test::decibels;
using rakit::test::FilterShape;
using rakit::test::largest_step;

namespace {

constexpr double sample_rate = 48000.0;
// 5 ms, the ramp of the buses.
constexpr std::uint32_t ramp_frames = 240;

// `frames` mono frames of a sine of `frequency` Hz with `amplitude`.
std::vector<float> sine(double frequency, double amplitude, std::size_t frames,
                        double rate = sample_rate) {
    std::vector<float> samples(frames);
    for (std::size_t frame = 0; frame < frames; ++frame) {
        samples[frame] =
            static_cast<float>(amplitude * std::sin(2.0 * std::numbers::pi * frequency *
                                                    static_cast<double>(frame) / rate));
    }
    return samples;
}

// The amplitude of the `frequency` part of the last `frames` frames of
// `samples`, a whole number of periods.
double amplitude_at(const std::vector<float>& samples, double frequency, std::size_t frames,
                    double rate = sample_rate) {
    const std::span<const float> last = std::span(samples).last(frames);
    return rakit::test::amplitude_of(last, frequency, samples.size() - frames, rate);
}

// The gain in dB of a filter for a tone of `frequency`, measured after one
// second, when the filter has settled.
double measured_db(FilterKind kind, double cutoff, double frequency, double rate = sample_rate) {
    Filter filter(kind, cutoff, rate, ramp_frames);
    std::vector<float> samples = sine(frequency, 0.5, static_cast<std::size_t>(rate), rate);
    filter.process(samples.data(), static_cast<std::uint32_t>(samples.size()), 1);
    // 0.1 seconds: a whole number of periods of each test tone.
    return decibels(amplitude_at(samples, frequency, static_cast<std::size_t>(rate / 10.0), rate) /
                    0.5);
}

float peak_of(const std::vector<float>& samples, std::size_t first = 0) {
    float peak = 0.0F;
    for (std::size_t index = first; index < samples.size(); ++index) {
        peak = std::max(peak, std::abs(samples[index]));
    }
    return peak;
}

// -1 dB of full scale.
const float ceiling_minus_1_db = static_cast<float>(std::pow(10.0, -1.0 / 20.0));

} // namespace

TEST_CASE("effects low-pass filter gives the Butterworth response at test tones") {
    for (const double frequency : {100.0, 500.0, 1000.0, 2000.0, 4000.0, 10000.0}) {
        const double expected =
            decibels(butterworth_gain(FilterShape::low_pass, frequency, 1000.0, sample_rate));
        const double measured = measured_db(FilterKind::low_pass, 1000.0, frequency);
        CHECK(std::abs(measured - expected) < 0.05);
    }
    // -3 dB at the cutoff, and 12 dB less for each octave far above it.
    CHECK(std::abs(measured_db(FilterKind::low_pass, 1000.0, 1000.0) + 3.01) < 0.05);
    CHECK(measured_db(FilterKind::low_pass, 1000.0, 4000.0) < -23.0);
}

TEST_CASE("effects high-pass filter gives the Butterworth response at test tones") {
    for (const double frequency : {100.0, 500.0, 1000.0, 2000.0, 4000.0, 10000.0}) {
        const double expected =
            decibels(butterworth_gain(FilterShape::high_pass, frequency, 1000.0, sample_rate));
        const double measured = measured_db(FilterKind::high_pass, 1000.0, frequency);
        CHECK(std::abs(measured - expected) < 0.05);
    }
    CHECK(std::abs(measured_db(FilterKind::high_pass, 1000.0, 1000.0) + 3.01) < 0.05);
    CHECK(measured_db(FilterKind::high_pass, 1000.0, 250.0) < -23.0);
}

TEST_CASE("effects voice filter moves each of its cutoffs alone") {
    // A change of only one cutoff, by an octave, or of none.
    for (const auto& [low, high] :
         {std::pair(2000.0, 100.0), std::pair(1000.0, 200.0), std::pair(1000.0, 100.0)}) {
        VoiceFilter filter;
        filter.start(1000.0, 100.0, sample_rate, ramp_frames);
        filter.set(low, high);
        std::vector<float> samples = sine(400.0, 0.5, 48000);
        filter.process_mono(plain_mix_loops(), samples.data(), 48000);
        const double expected =
            decibels(butterworth_gain(FilterShape::low_pass, 400.0, low, sample_rate) *
                     butterworth_gain(FilterShape::high_pass, 400.0, high, sample_rate));
        CHECK(std::abs(decibels(amplitude_at(samples, 400.0, 4800) / 0.5) - expected) < 0.01);
    }
}

TEST_CASE("effects filters keep the response at the lowest and the highest cutoff") {
    // 10 Hz at 192 kHz: the poles are very near the unit circle.
    constexpr double high_rate = 192000.0;
    for (const double frequency : {10.0, 20.0, 40.0}) {
        CHECK(std::abs(measured_db(FilterKind::low_pass, 10.0, frequency, high_rate) -
                       decibels(butterworth_gain(FilterShape::low_pass, frequency, 10.0,
                                                 high_rate))) < 0.05);
        CHECK(std::abs(measured_db(FilterKind::high_pass, 10.0, frequency, high_rate) -
                       decibels(butterworth_gain(FilterShape::high_pass, frequency, 10.0,
                                                 high_rate))) < 0.05);
    }
    // 0.45 times the rate at 8000 Hz.
    constexpr double low_rate = 8000.0;
    for (const double frequency : {1000.0, 3000.0, 3500.0}) {
        CHECK(std::abs(measured_db(FilterKind::low_pass, 3600.0, frequency, low_rate) -
                       decibels(butterworth_gain(FilterShape::low_pass, frequency, 3600.0,
                                                 low_rate))) < 0.05);
    }
}

TEST_CASE("effects filter keeps the state of each channel apart") {
    // Left: a 4 kHz tone. Right: silence.
    const std::vector<float> tone = sine(4000.0, 0.5, std::size_t{256} * 188);
    std::vector<float> stereo(tone.size() * 2);
    for (std::size_t frame = 0; frame < tone.size(); ++frame) {
        stereo[frame * 2] = tone[frame];
    }
    Filter filter(FilterKind::low_pass, 1000.0, sample_rate, ramp_frames);
    // In blocks, as the mixer does.
    for (std::size_t first = 0; first < tone.size(); first += 256) {
        filter.process(stereo.data() + (first * 2), 256, 2);
    }
    std::vector<float> left(tone.size());
    std::vector<float> right(tone.size());
    for (std::size_t frame = 0; frame < tone.size(); ++frame) {
        left[frame] = stereo[frame * 2];
        right[frame] = stereo[(frame * 2) + 1];
    }
    CHECK(std::abs(decibels(amplitude_at(left, 4000.0, 4800) / 0.5) -
                   decibels(butterworth_gain(FilterShape::low_pass, 4000.0, 1000.0, sample_rate))) <
          0.05);
    CHECK(peak_of(right) == 0.0F);
}

TEST_CASE("effects filter with no settings passes the frames with no change") {
    std::vector<float> samples = sine(440.0, 0.5, 1000);
    const std::vector<float> before = samples;
    Filter filter;
    filter.process(samples.data(), 1000, 1);
    CHECK(samples == before);
    CHECK(filter.is_silent());
}

TEST_CASE("effects filter tail becomes exact silence after its input stops") {
    Filter filter(FilterKind::low_pass, 10.0, sample_rate, ramp_frames);
    std::vector<float> samples = sine(5.0, 0.9, 48000);
    filter.process(samples.data(), 48000, 1);
    CHECK(!filter.is_silent());
    // Ten seconds of silence in blocks: the tail falls far below the
    // smallest float sample, then the state is zero.
    std::vector<float> silence(256);
    float last_block_peak = 1.0F;
    for (int block = 0; block < 2000; ++block) {
        std::ranges::fill(silence, 0.0F);
        filter.process(silence.data(), 256, 1);
        last_block_peak = peak_of(silence);
    }
    CHECK(filter.is_silent());
    CHECK(last_block_peak == 0.0F);
}

TEST_CASE("effects filter moves its cutoff in a straight line in octaves") {
    // 8000 Hz to 500 Hz in one second: after half of it, 2000 Hz.
    for (const double tone : {1000.0, 2000.0, 4000.0}) {
        Filter filter(FilterKind::low_pass, 8000.0, sample_rate, ramp_frames);
        std::vector<float> samples = sine(tone, 0.5, 48000);
        filter.set_cutoff(500.0, 48000);
        for (std::size_t first = 0; first < samples.size(); first += 240) {
            CHECK(filter.is_moving());
            filter.process(samples.data() + first, 240, 1);
        }
        CHECK(!filter.is_moving());
        // 10 ms around the middle, a whole number of periods.
        const std::span<const float> middle = std::span(samples).subspan(24000 - 240, 480);
        const double measured =
            decibels(rakit::test::amplitude_of(middle, tone, 24000 - 240, sample_rate) / 0.5);
        const double expected =
            decibels(butterworth_gain(FilterShape::low_pass, tone, 2000.0, sample_rate));
        CHECK(std::abs(measured - expected) < 0.1);
    }
}

TEST_CASE("effects filter has the response of its new cutoff after a move") {
    for (const FilterKind kind : {FilterKind::low_pass, FilterKind::high_pass}) {
        Filter moved(kind, 4000.0, sample_rate, ramp_frames);
        Filter fixed(kind, 1000.0, sample_rate, ramp_frames);
        moved.set_cutoff(1000.0, 1000);
        std::vector<float> first = sine(700.0, 0.5, 24000);
        std::vector<float> second = first;
        moved.process(first.data(), 24000, 1);
        fixed.process(second.data(), 24000, 1);
        for (std::size_t frame = 12000; frame < first.size(); ++frame) {
            CHECK(std::abs(first[frame] - second[frame]) < 1e-6F);
        }
    }
}

TEST_CASE("effects filter moves by at most one octave in each ramp") {
    Filter filter(FilterKind::low_pass, 8000.0, sample_rate, ramp_frames);
    // Four octaves need four ramps.
    filter.set_cutoff(500.0, 1);
    std::vector<float> silence(960);
    filter.process(silence.data(), 959, 1);
    CHECK(filter.is_moving());
    filter.process(silence.data(), 1, 1);
    CHECK(!filter.is_moving());
    // A move to the same cutoff is no move.
    filter.set_cutoff(500.0, 1000);
    CHECK(!filter.is_moving());
}

TEST_CASE("effects filter turns on and off with no click, and is then exactly off") {
    for (const FilterKind kind : {FilterKind::low_pass, FilterKind::high_pass}) {
        // A tone on a constant level: a filter that starts or ends at once
        // gives a step.
        std::vector<float> samples = sine(100.0, 0.25, 48000);
        for (float& sample : samples) {
            sample += 0.5F;
        }
        const std::vector<float> before = samples;
        Filter filter(kind, 0.0, sample_rate, ramp_frames);
        filter.process(samples.data(), 12000, 1);
        filter.set_cutoff(kind == FilterKind::low_pass ? 2000.0 : 40.0, 4800);
        filter.process(samples.data() + 12000, 12000, 1);
        CHECK(!filter.is_moving());
        CHECK(!filter.is_silent());
        filter.set_cutoff(0.0, 4800);
        filter.process(samples.data() + 24000, 12000, 1);
        CHECK(!filter.is_moving());
        CHECK(filter.is_silent());
        filter.process(samples.data() + 36000, 12000, 1);
        // The largest step of the tone itself is 0.0033.
        CHECK(largest_step(samples) < 0.006F);
        // 100 ms of the move and 5 ms of the change to no filter.
        CHECK(std::ranges::equal(std::span(samples).first(12000), std::span(before).first(12000)));
        CHECK(!std::ranges::equal(std::span(samples).subspan(29000, 40),
                                  std::span(before).subspan(29000, 40)));
        CHECK(std::ranges::equal(std::span(samples).subspan(24000 + 5040),
                                 std::span(before).subspan(24000 + 5040)));
    }
}

TEST_CASE("effects filter that turns off comes back for a new cutoff with no click") {
    std::vector<float> samples = sine(100.0, 0.5, 24000);
    Filter filter(FilterKind::high_pass, 20.0, sample_rate, ramp_frames);
    filter.process(samples.data(), 12000, 1);
    // One octave to fully open, then half of the change to no filter.
    filter.set_cutoff(0.0, 240);
    filter.process(samples.data() + 12000, 360, 1);
    CHECK(filter.is_moving());
    filter.set_cutoff(20.0, 240);
    filter.process(samples.data() + 12360, 24000 - 12360, 1);
    CHECK(!filter.is_moving());
    CHECK(largest_step(samples) < 0.008F);
    CHECK(std::abs(decibels(amplitude_at(samples, 100.0, 4800) / 0.5) -
                   decibels(butterworth_gain(FilterShape::high_pass, 100.0, 20.0, sample_rate))) <
          0.05);
}

TEST_CASE("effects filter that is off ignores a move to off") {
    Filter filter(FilterKind::low_pass, 0.0, sample_rate, ramp_frames);
    filter.set_cutoff(0.0, 240);
    CHECK(!filter.is_moving());
}

TEST_CASE("effects filter that turns on and off before any frame changes nothing") {
    for (const FilterKind kind : {FilterKind::low_pass, FilterKind::high_pass}) {
        std::vector<float> samples = sine(100.0, 0.5, 4800);
        const std::vector<float> before = samples;
        Filter filter(kind, 0.0, sample_rate, ramp_frames);
        filter.set_cutoff(200.0, 240);
        filter.set_cutoff(0.0, 240);
        CHECK(!filter.is_moving());
        filter.process(samples.data(), 4800, 1);
        CHECK(samples == before);
    }
}

TEST_CASE("effects filter gives the same frames for blocks of 16 and 480 frames while it moves") {
    const auto filtered = [](std::uint32_t block) {
        Filter filter(FilterKind::low_pass, 0.0, sample_rate, ramp_frames);
        std::vector<float> samples = sine(1000.0, 0.5, 9600);
        filter.set_cutoff(700.0, 2400);
        for (std::uint32_t first = 0; first < 4800; first += block) {
            filter.process(samples.data() + first, block, 1);
        }
        filter.set_cutoff(0.0, 2400);
        for (std::uint32_t first = 4800; first < 9600; first += block) {
            filter.process(samples.data() + first, block, 1);
        }
        return samples;
    };
    // Blocks of whole steps give the same coefficients at each frame.
    CHECK(filtered(16) == filtered(480));
}

TEST_CASE("effects limiter passes a quiet signal with no change, after its look-ahead") {
    Limiter limiter(LimiterSettings(), sample_rate, 1);
    // 1.5 ms at 48 kHz.
    CHECK(limiter.delay_frames() == 72);
    const std::vector<float> tone = sine(440.0, 0.8, 4800);
    std::vector<float> samples = tone;
    limiter.process(samples.data(), 4800);
    for (std::size_t frame = 0; frame < 72; ++frame) {
        CHECK(samples[frame] == 0.0F);
    }
    std::size_t same = 0;
    for (std::size_t frame = 72; frame < samples.size(); ++frame) {
        if (samples[frame] == tone[frame - 72]) {
            ++same;
        }
    }
    CHECK(same == samples.size() - 72);
}

TEST_CASE("effects limiter look-ahead is 1.5 ms at each sample rate") {
    CHECK(Limiter(LimiterSettings(), 8000.0, 2).delay_frames() == 12);
    CHECK(Limiter(LimiterSettings(), 44100.0, 2).delay_frames() == 66);
    CHECK(Limiter(LimiterSettings(), 192000.0, 8).delay_frames() == 288);
}

TEST_CASE("effects limiter keeps each peak of a loud signal at or under the ceiling") {
    for (const double ceiling_db : {-1.0, -6.0, 0.0}) {
        const auto ceiling = static_cast<float>(std::pow(10.0, ceiling_db / 20.0));
        Limiter limiter(LimiterSettings{.ceiling_db = ceiling_db, .release_ms = 50.0}, sample_rate,
                        1);
        // A tone that gets louder in steps, with sudden loud clicks.
        std::vector<float> samples = sine(220.0, 1.0, 48000);
        for (std::size_t frame = 0; frame < samples.size(); ++frame) {
            const std::size_t level = 1 + (frame / std::size_t{4800});
            samples[frame] *= static_cast<float>(level);
            if (frame % 7919 == 0) {
                samples[frame] = 12.0F;
            }
        }
        // In blocks of different sizes.
        std::size_t first = 0;
        for (std::uint32_t size = 1; first < samples.size(); size = ((size * 7) % 509) + 1) {
            const auto count =
                static_cast<std::uint32_t>(std::min<std::size_t>(size, samples.size() - first));
            limiter.process(samples.data() + first, count);
            first += count;
        }
        CHECK(peak_of(samples) <= ceiling);
        // It limits, it does not make the signal silent.
        CHECK(peak_of(samples, 24000) > 0.9F * ceiling);
    }
}

TEST_CASE("effects limiter lowers a loud constant level to the ceiling exactly") {
    Limiter limiter(LimiterSettings(), sample_rate, 1);
    std::vector<float> samples(4800, 2.0F);
    limiter.process(samples.data(), 4800);
    // The gain falls in a straight line over the look-ahead, so that the
    // first loud frame leaves the delay at the ceiling.
    CHECK(samples[71] == 0.0F);
    CHECK(std::abs(samples[72] - ceiling_minus_1_db) < 1e-6F);
    CHECK(std::abs(samples[4799] - ceiling_minus_1_db) < 1e-6F);
}

TEST_CASE("effects limiter gives the same gain to all channels") {
    Limiter limiter(LimiterSettings(), sample_rate, 2);
    // Left: 2.0, right: 0.5.
    std::vector<float> samples(std::size_t{4800} * 2);
    for (std::size_t frame = 0; frame < 4800; ++frame) {
        samples[frame * 2] = 2.0F;
        samples[(frame * 2) + 1] = 0.5F;
    }
    limiter.process(samples.data(), 4800);
    CHECK(std::abs(samples[std::size_t{4799} * 2] - ceiling_minus_1_db) < 1e-6F);
    CHECK(std::abs(samples[(std::size_t{4799} * 2) + 1] - (ceiling_minus_1_db / 4.0F)) < 1e-6F);
}

TEST_CASE("effects limiter releases with its time constant") {
    // A loud level of 2.0 for 0.1 s, then a quiet level of 0.1.
    Limiter limiter(LimiterSettings{.ceiling_db = -1.0, .release_ms = 100.0}, sample_rate, 1);
    std::vector<float> samples(48000, 0.1F);
    std::fill_n(samples.begin(), 4800, 2.0F);
    limiter.process(samples.data(), 48000);
    // The gain was ceiling / 2. The first quiet frame leaves the delay at
    // frame 4800 + 72, and the average of the window then rises in a
    // straight line over 72 frames. The release counts from the middle of
    // that rise.
    const double start_gain = static_cast<double>(ceiling_minus_1_db) / 2.0;
    const std::size_t release_start = 4800 + 72 + 36;
    const auto gain_at = [&](std::size_t frame) {
        return static_cast<double>(samples[frame]) / 0.1;
    };
    // After one time constant, 63% of the way back: 1 - (1 - g) / e.
    const double after_one = 1.0 - ((1.0 - start_gain) * std::exp(-1.0));
    CHECK(std::abs(gain_at(release_start + 4800) - after_one) < 2e-3);
    const double after_three = 1.0 - ((1.0 - start_gain) * std::exp(-3.0));
    CHECK(std::abs(gain_at(release_start + 14400) - after_three) < 2e-3);
}
