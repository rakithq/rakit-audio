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

// The coefficients of the 2-pole Butterworth filter of `kind` with its
// cutoff at `cutoff_hz` (see Filter).
BiquadCoefficients butterworth(FilterKind kind, double cutoff_hz, double sample_rate) noexcept {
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
    BiquadCoefficients coefficients;
    if (kind == FilterKind::low_pass) {
        coefficients.b0 = one_minus_cosine * half * scale;
        coefficients.b1 = one_minus_cosine * scale;
    } else {
        const double one_plus_cosine = 1.0 + cosine;
        coefficients.b0 = one_plus_cosine * half * scale;
        coefficients.b1 = -one_plus_cosine * scale;
    }
    coefficients.b2 = coefficients.b0;
    coefficients.a1 = -(cosine + cosine) * scale;
    coefficients.a2 = (1.0 - alpha) * scale;
    return coefficients;
}

} // namespace

Filter::Filter(FilterKind kind, double cutoff_hz, double sample_rate) noexcept
    : active_(true), coefficients_(butterworth(kind, cutoff_hz, sample_rate)) {}

void Filter::process(float* frames, std::uint32_t frame_count,
                     std::uint32_t channel_count) noexcept {
    if (!active_) {
        return;
    }
    const std::span<std::array<double, 2>> states(state_);
    const BiquadCoefficients& coefficients = coefficients_;
    for (std::uint32_t channel = 0; channel < channel_count; ++channel) {
        std::array<double, 2>& state = states[channel];
        double first = state[0];
        double second = state[1];
        float* sample = frames + channel;
        for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
            const auto input = static_cast<double>(*sample);
            const double out = (coefficients.b0 * input) + first;
            first = (coefficients.b1 * input) - (coefficients.a1 * out) + second;
            second = (coefficients.b2 * input) - (coefficients.a2 * out);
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

void VoiceFilter::start(double low_pass_hz, double high_pass_hz, double sample_rate,
                        std::uint32_t ramp_frames) noexcept {
    sample_rate_ = sample_rate;
    ramp_frames_ = ramp_frames;
    ramp_left_ = 0;
    start_stage(low_, low_pass_hz);
    start_stage(high_, high_pass_hz);
}

void VoiceFilter::start_stage(Stage& stage, double cutoff_hz) const noexcept {
    stage = Stage();
    if (cutoff_hz > 0.0) {
        stage.on = true;
        stage.cutoff = clamp_cutoff(cutoff_hz);
        stage.target = stage.cutoff;
        set_coefficients(stage);
    }
}

void VoiceFilter::set_coefficients(Stage& stage) const noexcept {
    // The prewarped cutoff of the bilinear transform, and the damping
    // 1 / Q = sqrt(2) of the Butterworth filter.
    const double half_turn = std::acos(-1.0);
    const double prewarp = std::tan(half_turn * stage.cutoff / sample_rate_);
    // NOLINTNEXTLINE(modernize-use-std-numbers): the core does not use <numbers>.
    const double damping = std::sqrt(2.0);
    stage.a1 = 1.0 / (1.0 + (prewarp * (prewarp + damping)));
    stage.a2 = prewarp * stage.a1;
    stage.a3 = prewarp * stage.a2;
}

double VoiceFilter::clamp_cutoff(double cutoff_hz) const noexcept {
    return std::clamp(cutoff_hz, min_cutoff_hz, max_cutoff_hz(sample_rate_));
}

void VoiceFilter::set(double low_pass_hz, double high_pass_hz) noexcept {
    if (low_.on) {
        low_.target = clamp_cutoff(low_pass_hz);
    }
    if (high_.on) {
        high_.target = clamp_cutoff(high_pass_hz);
    }
    // At most one octave for each ramp length: a faster move leaves the
    // state of the filter far from the new cutoff, and the output thumps.
    double octaves = 1.0;
    for (const Stage* stage : {&low_, &high_}) {
        if (stage->on) {
            octaves = std::max(octaves, std::abs(std::log2(stage->target / stage->cutoff)));
        }
    }
    ramp_left_ = static_cast<std::uint32_t>(std::ceil(octaves)) * ramp_frames_;
}

void VoiceFilter::glide(std::uint32_t frames) noexcept {
    // The part of the distance in octaves that these frames cover.
    const double part = static_cast<double>(frames) / static_cast<double>(ramp_left_);
    ramp_left_ -= frames;
    for (Stage* stage : {&low_, &high_}) {
        if (stage->on && stage->cutoff != stage->target) {
            stage->cutoff = ramp_left_ == 0
                                ? stage->target
                                : stage->cutoff * std::pow(stage->target / stage->cutoff, part);
            set_coefficients(*stage);
        }
    }
}

void VoiceFilter::process(float* frames, std::uint32_t frame_count, bool mono) noexcept {
    constexpr std::uint32_t channels = 2;
    while (frame_count > 0) {
        std::uint32_t part = frame_count;
        if (ramp_left_ > 0) {
            part = std::min({part, step_frames, ramp_left_});
            glide(part);
        }
        if (low_.on && mono) {
            process_stage<1, true>(low_, frames, part);
        } else if (low_.on) {
            process_stage<2, true>(low_, frames, part);
        }
        if (high_.on && mono) {
            process_stage<1, false>(high_, frames, part);
        } else if (high_.on) {
            process_stage<2, false>(high_, frames, part);
        }
        frames += std::size_t{part} * channels;
        frame_count -= part;
    }
}

template <std::uint32_t Channels, bool LowPass>
void VoiceFilter::process_stage(Stage& stage, float* frames, std::uint32_t frame_count) noexcept {
    // One loop over the frames for all channels, with the state in locals.
    constexpr std::uint32_t stride = 2;
    // NOLINTNEXTLINE(modernize-use-std-numbers): the core does not use <numbers>.
    const double damping = std::sqrt(2.0);
    // Locals, so that the writes to the frames cannot change them.
    const double first = stage.a1;
    const double second = stage.a2;
    const double third = stage.a3;
    std::array<std::array<double, 2>, Channels> states{};
    for (std::uint32_t channel = 0; channel < Channels; ++channel) {
        states.at(channel) = std::span(stage.state)[channel];
    }
    float* sample = frames;
    for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
        for (std::uint32_t channel = 0; channel < Channels; ++channel) {
            std::array<double, 2>& state = states.at(channel);
            const auto input = static_cast<double>(std::span(sample, Channels)[channel]);
            // The two integrators: band-pass out `band`, low-pass out `out`.
            const double rest = input - state[1];
            const double band = (first * state[0]) + (second * rest);
            const double out = state[1] + (second * state[0]) + (third * rest);
            state[0] = band + band - state[0];
            state[1] = out + out - state[1];
            const double result = LowPass ? out : input - (damping * band) - out;
            std::span(sample, Channels)[channel] = static_cast<float>(result);
        }
        sample += stride;
    }
    for (std::uint32_t channel = 0; channel < Channels; ++channel) {
        std::array<double, 2>& state = states.at(channel);
        if (std::abs(state[0]) < silent_state && std::abs(state[1]) < silent_state) {
            state = {0.0, 0.0};
        }
        std::span(stage.state)[channel] = state;
    }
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
