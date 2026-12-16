// Measures of test tones: the amplitude of one frequency in samples, decibels,
// and the expected gain of the bus filters.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>

namespace rakit::test {

// The amplitude of the `frequency` part of `samples`, whose first sample is
// frame `first_frame` of the tone, at `rate` frames per second. The samples
// must hold a whole number of periods.
inline double amplitude_of(std::span<const float> samples, double frequency,
                           std::size_t first_frame, double rate) {
    double sine_part = 0.0;
    double cosine_part = 0.0;
    for (std::size_t index = 0; index < samples.size(); ++index) {
        const double angle =
            2.0 * std::numbers::pi * frequency * static_cast<double>(first_frame + index) / rate;
        sine_part += static_cast<double>(samples[index]) * std::sin(angle);
        cosine_part += static_cast<double>(samples[index]) * std::cos(angle);
    }
    return 2.0 * std::hypot(sine_part, cosine_part) / static_cast<double>(samples.size());
}

// The largest difference of two samples in a row.
inline float largest_step(std::span<const float> samples) {
    float step = 0.0F;
    for (std::size_t index = 1; index < samples.size(); ++index) {
        step = std::max(step, std::abs(samples[index] - samples[index - 1]));
    }
    return step;
}

inline double decibels(double gain) {
    return 20.0 * std::log10(gain);
}

enum class FilterShape : std::uint8_t {
    low_pass,
    high_pass,
};

// The gain of the 2-pole Butterworth low-pass filter after the bilinear
// transform with a prewarped cutoff: 1 / sqrt(1 + (tan(pi f / fs) /
// tan(pi fc / fs))^4). The high-pass filter has the ratio the other way.
inline double butterworth_gain(FilterShape shape, double frequency, double cutoff, double rate) {
    const double warped = std::tan(std::numbers::pi * frequency / rate);
    const double warped_cutoff = std::tan(std::numbers::pi * cutoff / rate);
    const double ratio =
        shape == FilterShape::low_pass ? warped / warped_cutoff : warped_cutoff / warped;
    return 1.0 / std::sqrt(1.0 + std::pow(ratio, 4.0));
}

} // namespace rakit::test
