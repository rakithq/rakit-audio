#include "core/effects.hpp"

#include "core/filter_math.hpp"
#include "core/mix_loops.hpp"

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

// The damping 1 / Q of a Butterworth filter.
double butterworth_damping() noexcept {
    // NOLINTNEXTLINE(modernize-use-std-numbers): the core does not use <numbers>.
    const double damping = std::sqrt(2.0);
    return damping;
}

// The coefficients of the filter with its cutoff at `cutoff_hz` (see
// Filter).
FilterCoefficients coefficients_of(double cutoff_hz, double sample_rate) noexcept {
    // The prewarped cutoff of the bilinear transform. The core does not use
    // <numbers> (coding-conventions.md, section 3.2).
    const double half_turn = std::acos(-1.0);
    const double prewarp = std::tan(half_turn * cutoff_hz / sample_rate);
    FilterCoefficients coefficients;
    coefficients.a1 = 1.0 / (1.0 + (prewarp * (prewarp + butterworth_damping())));
    coefficients.a2 = prewarp * coefficients.a1;
    coefficients.a3 = prewarp * coefficients.a2;
    return coefficients;
}

// `state`, or zero for a tail that is far below the smallest audible level.
std::array<double, 2> without_tail(const std::array<double, 2>& state) noexcept {
    if (std::abs(state[0]) < silent_state && std::abs(state[1]) < silent_state) {
        return {0.0, 0.0};
    }
    return state;
}

} // namespace

Filter::Filter(FilterKind kind, double cutoff_hz, double sample_rate,
               std::uint32_t ramp_frames) noexcept
    : kind_(kind), on_(cutoff_hz > 0.0), sample_rate_(sample_rate), ramp_frames_(ramp_frames),
      cutoff_(cutoff_hz), target_(cutoff_hz), wet_frames_(ramp_frames) {
    if (on_) {
        coefficients_ = coefficients_of(cutoff_, sample_rate_);
    }
}

double Filter::open_cutoff() const noexcept {
    return kind_ == FilterKind::low_pass ? max_cutoff_hz(sample_rate_) : min_cutoff_hz;
}

void Filter::set_cutoff(double cutoff_hz, std::uint32_t frames) noexcept {
    closing_ = cutoff_hz == 0.0;
    if (closing_ && wet_frames_ == 0) {
        // No frame had the filter in it yet, so there is no change to make
        // smooth.
        on_ = false;
    }
    if (!on_) {
        if (closing_) {
            return;
        }
        on_ = true;
        wet_frames_ = 0;
        cutoff_ = open_cutoff();
        coefficients_ = coefficients_of(cutoff_, sample_rate_);
    }
    target_ = closing_ ? open_cutoff() : cutoff_hz;
    // A faster move leaves the state of the filter far from the new cutoff,
    // and the output thumps.
    const double octaves = std::abs(std::log2(target_ / cutoff_));
    glide_left_ =
        target_ == cutoff_
            ? 0
            : std::max(frames, static_cast<std::uint32_t>(std::ceil(octaves * ramp_frames_)));
}

void Filter::take_over(const Filter& old, std::uint32_t frames) noexcept {
    const double cutoff = wanted_cutoff();
    *this = old;
    if (wanted_cutoff() != cutoff) {
        set_cutoff(cutoff, frames);
    }
}

void Filter::glide(std::uint32_t frames) noexcept {
    // The part of the distance in octaves that these frames cover.
    const double part = static_cast<double>(frames) / static_cast<double>(glide_left_);
    glide_left_ -= frames;
    cutoff_ = glide_left_ == 0 ? target_ : cutoff_ * std::pow(target_ / cutoff_, part);
    coefficients_ = coefficients_of(cutoff_, sample_rate_);
}

std::uint32_t Filter::wet_target() const noexcept {
    return closing_ && glide_left_ == 0 ? 0 : ramp_frames_;
}

bool Filter::is_moving() const noexcept {
    return on_ && (glide_left_ > 0 || closing_ || wet_frames_ != ramp_frames_);
}

void Filter::process(float* frames, std::uint32_t frame_count,
                     std::uint32_t channel_count) noexcept {
    while (on_ && frame_count > 0) {
        std::uint32_t part = frame_count;
        const std::uint32_t wet_end = wet_target();
        if (glide_left_ > 0) {
            part = std::min({part, step_frames, glide_left_});
            glide(part);
        }
        const bool mixed = wet_frames_ != wet_end;
        const bool opens = wet_frames_ < wet_end;
        if (mixed) {
            part = std::min(part, opens ? wet_end - wet_frames_ : wet_frames_ - wet_end);
        }
        const double wet_step = opens ? 1.0 : -1.0;
        if (kind_ == FilterKind::low_pass && mixed) {
            run<true, true>(frames, part, channel_count, wet_step);
        } else if (kind_ == FilterKind::low_pass) {
            run<true, false>(frames, part, channel_count, 0.0);
        } else if (mixed) {
            run<false, true>(frames, part, channel_count, wet_step);
        } else {
            run<false, false>(frames, part, channel_count, 0.0);
        }
        if (mixed) {
            wet_frames_ = opens ? wet_frames_ + part : wet_frames_ - part;
        }
        if (wet_frames_ == 0 && closing_) {
            on_ = false;
            state_ = {};
        }
        frames += std::size_t{part} * channel_count;
        frame_count -= part;
    }
}

template <bool LowPass, bool Mixed>
void Filter::run(float* frames, std::uint32_t frame_count, std::uint32_t channel_count,
                 double wet_step) noexcept {
    // Two channels at a time: the processor works on both at once.
    std::uint32_t channel = 0;
    for (; channel + 2 <= channel_count; channel += 2) {
        run_channels<LowPass, Mixed, 2>(frames, channel, frame_count, channel_count, wet_step);
    }
    if (channel < channel_count) {
        run_channels<LowPass, Mixed, 1>(frames, channel, frame_count, channel_count, wet_step);
    }
}

template <bool LowPass, bool Mixed, std::uint32_t Channels>
void Filter::run_channels(float* frames, std::uint32_t first_channel, std::uint32_t frame_count,
                          std::uint32_t channel_count, double wet_step) noexcept {
    const double damping = butterworth_damping();
    // Copies, so that the writes to the frames cannot change them.
    const FilterCoefficients coefficients = coefficients_;
    const double ramp = ramp_frames_;
    const double wet_frames = wet_frames_;
    const std::span<std::array<double, 2>> all_states(state_);
    std::array<std::array<double, 2>, Channels> states{};
    for (std::uint32_t channel = 0; channel < Channels; ++channel) {
        states.at(channel) = all_states[first_channel + channel];
    }
    float* sample = frames + first_channel;
    for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
        for (std::uint32_t channel = 0; channel < Channels; ++channel) {
            float& value = std::span(sample, Channels)[channel];
            const auto input = static_cast<double>(value);
            const double out =
                filter_sample<LowPass>(coefficients, damping, states.at(channel), input);
            if constexpr (Mixed) {
                const double wet = wet_frames + (wet_step * (frame + 1));
                value = static_cast<float>(input + ((out - input) * wet / ramp));
            } else {
                value = static_cast<float>(out);
            }
        }
        sample += channel_count;
    }
    for (std::uint32_t channel = 0; channel < Channels; ++channel) {
        all_states[first_channel + channel] = without_tail(states.at(channel));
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
        stage.coefficients = coefficients_of(stage.cutoff, sample_rate_);
    }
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
    bool moves = false;
    for (const Stage* stage : {&low_, &high_}) {
        if (stage->on && stage->target != stage->cutoff) {
            moves = true;
            octaves = std::max(octaves, std::abs(std::log2(stage->target / stage->cutoff)));
        }
    }
    // A change of another value of the voice comes here with the same cutoffs.
    ramp_left_ = moves ? static_cast<std::uint32_t>(std::ceil(octaves)) * ramp_frames_ : 0;
}

bool VoiceFilter::has_cutoffs(double low_pass_hz, double high_pass_hz) const noexcept {
    const auto has = [this](const Stage& stage, double cutoff_hz) noexcept {
        return stage.on ? cutoff_hz > 0.0 && stage.target == clamp_cutoff(cutoff_hz)
                        : cutoff_hz <= 0.0;
    };
    return has(low_, low_pass_hz) && has(high_, high_pass_hz);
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
            stage->coefficients = coefficients_of(stage->cutoff, sample_rate_);
        }
    }
}

std::uint32_t VoiceFilter::next_part(std::uint32_t frames) noexcept {
    if (ramp_left_ == 0) {
        return frames;
    }
    const std::uint32_t part = std::min({frames, step_frames, ramp_left_});
    glide(part);
    return part;
}

void VoiceFilter::process(float* frames, std::uint32_t frame_count) noexcept {
    constexpr std::uint32_t channels = 2;
    while (frame_count > 0) {
        const std::uint32_t part = next_part(frame_count);
        if (low_.on) {
            process_stage<true>(low_, frames, part);
        }
        if (high_.on) {
            process_stage<false>(high_, frames, part);
        }
        frames += std::size_t{part} * channels;
        frame_count -= part;
    }
}

void VoiceFilter::process_mono(const MixLoops& loops, float* samples,
                               std::uint32_t count) noexcept {
    const double damping = butterworth_damping();
    while (count > 0) {
        const std::uint32_t part = next_part(count);
        for (Stage* stage : {&low_, &high_}) {
            if (stage->on) {
                std::array<double, 2>& state = stage->state.front();
                loops.filter(
                    FixedFilter{
                        .coefficients = stage->coefficients,
                        .damping = damping,
                        .kind = stage == &low_ ? FilterKind::low_pass : FilterKind::high_pass,
                    },
                    state.data(), samples, part);
                state = without_tail(state);
            }
        }
        samples += part;
        count -= part;
    }
}

template <bool LowPass>
void VoiceFilter::process_stage(Stage& stage, float* frames, std::uint32_t frame_count) noexcept {
    // One loop over the frames for both channels, with the state in locals.
    constexpr std::size_t channels = 2;
    const double damping = butterworth_damping();
    // A copy, so that the writes to the frames cannot change it.
    const FilterCoefficients coefficients = stage.coefficients;
    std::array<std::array<double, 2>, channels> states = stage.state;
    for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
        for (std::size_t channel = 0; channel < channels; ++channel) {
            float& value = std::span(frames, channels)[channel];
            value = static_cast<float>(filter_sample<LowPass>(
                coefficients, damping, states.at(channel), static_cast<double>(value)));
        }
        frames += channels;
    }
    for (std::size_t channel = 0; channel < channels; ++channel) {
        std::span(stage.state)[channel] = without_tail(states.at(channel));
    }
}

Limiter::Limiter(const LimiterSettings& settings, double sample_rate,
                 std::uint32_t channel_count) noexcept
    : ceiling_(gain_of_db(settings.ceiling_db)), highest_(ceiling_), ceiling_start_(ceiling_),
      ceiling_end_(ceiling_),
      release_(std::exp(-1.0 / (settings.release_ms / milliseconds_per_second * sample_rate))),
      channel_count_(channel_count),
      lookahead_(std::clamp(
          static_cast<std::uint32_t>(std::lround(limiter_lookahead_seconds * sample_rate)),
          std::uint32_t{1}, max_lookahead_frames)),
      window_(lookahead_ + 1), average_sum_(window_) {
    // Before the first frame, the window holds silence, which needs gain 1.
    std::ranges::fill(average_values_, 1.0);
}

void Limiter::take_over(const Limiter& old, std::uint32_t frames) noexcept {
    const float ceiling = ceiling_end_;
    const double release = release_;
    *this = old;
    release_ = release;
    if (ceiling_end_ != ceiling) {
        ceiling_start_ = ceiling_;
        ceiling_end_ = ceiling;
        ceiling_frames_ = frames;
        ceiling_frame_ = 0;
        ceiling_moves_ = true;
    }
}

void Limiter::step_ceiling() noexcept {
    const auto ceiling_at = [this](std::uint32_t frame) noexcept {
        return frame >= ceiling_frames_
                   ? ceiling_end_
                   : ceiling_start_ + ((ceiling_end_ - ceiling_start_) * static_cast<float>(frame) /
                                       static_cast<float>(ceiling_frames_));
    };
    ++ceiling_frame_;
    ceiling_ = ceiling_at(ceiling_frame_);
    highest_ =
        std::max(ceiling_, ceiling_at(ceiling_frame_ - std::min(ceiling_frame_, lookahead_)));
    ceiling_moves_ = ceiling_frame_ < ceiling_frames_ + lookahead_;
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
    const std::span<double> averages(average_values_);
    for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
        if (ceiling_moves_) {
            step_ceiling();
        }
        float* samples = frames + (std::size_t{frame} * channel_count_);
        float peak = 0.0F;
        for (std::uint32_t channel = 0; channel < channel_count_; ++channel) {
            peak = std::max(peak, std::abs(samples[channel]));
        }
        const double needed =
            peak > ceiling_ ? static_cast<double>(ceiling_) / static_cast<double>(peak) : 1.0;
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
            samples[channel] = std::clamp(out, -highest_, highest_);
        }
        delay_position_ = (delay_position_ + 1) % lookahead_;
    }
}

} // namespace rakit::audio
