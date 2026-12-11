#include "core/effects.hpp"

#include "core/decibels.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio {
namespace {

// A state value below this is a tail far under the smallest level that a
// float sample of an output can carry, so it becomes zero.
constexpr double silent_state = 1e-20;

constexpr double milliseconds_per_second = 1000.0;

} // namespace

Filter::Filter(FilterKind kind, double cutoff_hz, double sample_rate) noexcept : active_(true) {
    // The bilinear transform of the 2-pole Butterworth filter with its
    // cutoff prewarped: the biquad of the Audio EQ Cookbook (Robert
    // Bristow-Johnson) with Q = 1 / sqrt(2). 1 - cos(w) is written as
    // 2 sin(w / 2)^2, which keeps its precision at a low cutoff.
    constexpr double half = 0.5;
    // The core does not use <numbers> (coding-conventions.md, section 3.2).
    const double half_turn = std::acos(-1.0);
    const double angle = 2.0 * half_turn * cutoff_hz / sample_rate;
    const double half_sine = std::sin(angle * half);
    const double one_minus_cosine = 2.0 * half_sine * half_sine;
    const double cosine = 1.0 - one_minus_cosine;
    // NOLINTNEXTLINE(modernize-use-std-numbers): the core does not use <numbers>.
    const double alpha = std::sin(angle) / std::sqrt(2.0);
    // All coefficients are divided by the first feedback coefficient.
    const double scale = 1.0 / (1.0 + alpha);
    if (kind == FilterKind::low_pass) {
        b0_ = one_minus_cosine * half * scale;
        b1_ = one_minus_cosine * scale;
    } else {
        const double one_plus_cosine = 1.0 + cosine;
        b0_ = one_plus_cosine * half * scale;
        b1_ = -one_plus_cosine * scale;
    }
    b2_ = b0_;
    a1_ = -(cosine + cosine) * scale;
    a2_ = (1.0 - alpha) * scale;
}

void Filter::process(float* frames, std::uint32_t frame_count,
                     std::uint32_t channel_count) noexcept {
    if (!active_) {
        return;
    }
    const std::span<std::array<double, 2>> states(state_);
    for (std::uint32_t channel = 0; channel < channel_count; ++channel) {
        std::array<double, 2>& state = states[channel];
        double first = state[0];
        double second = state[1];
        float* sample = frames + channel;
        for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
            const auto input = static_cast<double>(*sample);
            const double out = (b0_ * input) + first;
            first = (b1_ * input) - (a1_ * out) + second;
            second = (b2_ * input) - (a2_ * out);
            *sample = static_cast<float>(out);
            sample += channel_count;
        }
        if (std::abs(first) < silent_state && std::abs(second) < silent_state) {
            first = 0.0;
            second = 0.0;
        }
        state = {first, second};
    }
}

bool Filter::is_silent() const noexcept {
    return std::ranges::all_of(state_, [](const std::array<double, 2>& state) noexcept {
        return state[0] == 0.0 && state[1] == 0.0;
    });
}

Limiter::Limiter(const LimiterSettings& settings, double sample_rate,
                 std::uint32_t channel_count) noexcept
    : ceiling_(gain_of_db(settings.ceiling_db)),
      release_(std::exp(-1.0 / (settings.release_ms / milliseconds_per_second * sample_rate))),
      channel_count_(channel_count),
      lookahead_(std::clamp(
          static_cast<std::uint32_t>(std::lround(limiter_lookahead_seconds * sample_rate)),
          std::uint32_t{1}, max_lookahead_frames)),
      window_(lookahead_ + 1), average_sum_(window_) {
    // Before the first frame, the window holds silence, which needs gain 1.
    std::ranges::fill(average_values_, 1.0);
}

double Limiter::window_minimum(double needed) noexcept {
    constexpr std::uint32_t capacity = max_lookahead_frames + 1;
    const std::span<double> values(minimum_values_);
    const std::span<std::uint64_t> frames(minimum_frames_);
    // Values that left the window go first, then the values that are not
    // lower than the new one: they can never be the minimum again.
    while (minimum_count_ > 0 && frames[minimum_first_] + window_ <= frame_number_) {
        minimum_first_ = (minimum_first_ + 1) % capacity;
        --minimum_count_;
    }
    while (minimum_count_ > 0 &&
           values[(minimum_first_ + minimum_count_ - 1) % capacity] >= needed) {
        --minimum_count_;
    }
    const std::uint32_t last = (minimum_first_ + minimum_count_) % capacity;
    values[last] = needed;
    frames[last] = frame_number_;
    ++minimum_count_;
    ++frame_number_;
    return values[minimum_first_];
}

void Limiter::process(float* frames, std::uint32_t frame_count) noexcept {
    const auto ceiling = static_cast<double>(ceiling_);
    const std::span<double> averages(average_values_);
    for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
        float* samples = frames + (std::size_t{frame} * channel_count_);
        float peak = 0.0F;
        for (std::uint32_t channel = 0; channel < channel_count_; ++channel) {
            peak = std::max(peak, std::abs(samples[channel]));
        }
        const double needed = peak > ceiling_ ? ceiling / static_cast<double>(peak) : 1.0;
        // The average of the window minimum over the window falls in a
        // straight line before each peak, and each value in it is not above
        // the gain of the frame that leaves the delay now.
        const double minimum = window_minimum(needed);
        average_sum_ += minimum - averages[average_position_];
        averages[average_position_] = minimum;
        average_position_ = (average_position_ + 1) % window_;
        const double average = average_sum_ / window_;
        gain_ = average < gain_ ? average : average + ((gain_ - average) * release_);
        float* delayed = delay_.data() + (std::size_t{delay_position_} * channel_count_);
        for (std::uint32_t channel = 0; channel < channel_count_; ++channel) {
            const auto out = static_cast<float>(static_cast<double>(delayed[channel]) * gain_);
            delayed[channel] = samples[channel];
            samples[channel] = std::clamp(out, -ceiling_, ceiling_);
        }
        delay_position_ = (delay_position_ + 1) % lookahead_;
    }
}

} // namespace rakit::audio
