#include "core/reverb.hpp"

#include "core/output_format.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio {
namespace {

constexpr double milliseconds_per_second = 1000.0;

// The delays of the eight lines at room size 1 in milliseconds, with no
// simple ratios, so that their echoes do not fall together. Room size 0 is
// smallest_room times that, and the sizes between move in equal ratios.
constexpr std::array<double, 8> line_ms = {59.7, 66.7, 77.8, 85.5, 93.8, 100.0, 109.0, 116.5};
constexpr double smallest_room = 0.125;

// The delays and the gains of the all-pass filters.
constexpr std::array<double, 4> diffuser_ms = {2.96, 2.23, 7.90, 5.77};
constexpr std::array<float, 4> diffuser_gains = {0.7F, 0.7F, 0.6F, 0.6F};

// The frequency at which `damping` gives the decay time, and the part of the
// decay time that full damping takes away there.
constexpr double damping_hz = 5000.0;
constexpr double most_damping = 0.9;
// The lowest gain of the low-pass filter of a line at damping_hz. A lower
// one would put its cutoff so low that the low frequencies also fall fast.
constexpr double least_high_gain = 0.05;

// A value below this (-180 dB) is far under the smallest audible level, so
// it becomes zero: a tail ends, and no value gets so small that it is
// subnormal, which would make the math slow.
constexpr float silent_level = 1e-9F;
// A larger input, or one that is not a number, is an error of an effect
// before the reverb. It would stay in the lines for the whole tail, so it
// counts as silence.
constexpr float largest_input = 1e6F;

float without_tiny(float value) noexcept {
    return std::abs(value) < silent_level ? 0.0F : value;
}

float checked_input(float value) noexcept {
    return std::abs(value) <= largest_input ? value : 0.0F;
}

bool is_prime(std::uint32_t number) noexcept {
    for (std::uint32_t divisor = 2; divisor * divisor <= number; ++divisor) {
        if (number % divisor == 0) {
            return false;
        }
    }
    return number > 1;
}

// The first prime number from `number` on. Delays with prime lengths have no
// common echoes.
std::uint32_t prime_from(std::uint32_t number) noexcept {
    while (!is_prime(number)) {
        ++number;
    }
    return number;
}

std::uint32_t frames_of(double milliseconds, double sample_rate) noexcept {
    return static_cast<std::uint32_t>(
        std::lround(milliseconds / milliseconds_per_second * sample_rate));
}

// The lengths of the rings for a room size. The line lengths rise, so each
// one is another prime number.
struct Lengths {
    std::array<std::uint32_t, line_ms.size()> lines{};
    std::array<std::uint32_t, diffuser_ms.size()> diffusers{};

    Lengths(double room_size, double sample_rate) noexcept {
        const double scale = std::pow(smallest_room, 1.0 - room_size);
        const std::span<std::uint32_t> line_lengths(lines);
        const std::span<std::uint32_t> diffuser_lengths(diffusers);
        std::uint32_t last = 0;
        for (std::size_t line = 0; line < line_ms.size(); ++line) {
            const double delay = std::span(line_ms)[line] * scale;
            last = prime_from(std::max(frames_of(delay, sample_rate), last + 1));
            line_lengths[line] = last;
        }
        for (std::size_t index = 0; index < diffuser_ms.size(); ++index) {
            diffuser_lengths[index] =
                prime_from(frames_of(std::span(diffuser_ms)[index], sample_rate));
        }
    }
};

// The gain for a delay of `frames` in a loop that falls by 60 dB in
// `seconds`.
double decay_gain(std::uint32_t frames, double seconds, double sample_rate) noexcept {
    constexpr double tenfold = 10.0;
    constexpr double tenfolds_in_60_db = 3.0;
    return std::pow(tenfold, -tenfolds_in_60_db * frames / (seconds * sample_rate));
}

// The feedback of the one-pole low-pass filter (1 - a) / (1 - a / z) whose
// gain at the angle with `cosine` is `gain`, from 0 to 1.
double low_pass_feedback(double gain, double cosine) noexcept {
    // The smaller root of (1 - g^2) a^2 - 2 (1 - g^2 cos) a + (1 - g^2) = 0.
    const double square = gain * gain;
    const double outer = 1.0 - square;
    const double middle = 1.0 - (square * cosine);
    return outer / (middle + std::sqrt((middle * middle) - (outer * outer)));
}

// The places of the channels in a frame (the order of WAV files), next to
// low_frequency_channel.
constexpr std::size_t front_left = 0;
constexpr std::size_t front_right = 1;
constexpr std::size_t center = 2;
constexpr std::size_t back_left = 4;
constexpr std::size_t back_right = 5;
constexpr std::size_t side_left = 6;
constexpr std::size_t side_right = 7;

struct Sides {
    float left;
    float right;
};

// The sum of the channels of one frame on each side.
Sides inputs_of(std::span<const float> channels) noexcept {
    // The center sound has the same energy on two inputs as on one.
    constexpr float center_gain = 0.70710678F;
    Sides sides{.left = channels[front_left], .right = channels[front_right]};
    if (channels.size() > back_right) {
        sides.left += (center_gain * channels[center]) + channels[back_left];
        sides.right += (center_gain * channels[center]) + channels[back_right];
    }
    if (channels.size() > side_right) {
        sides.left += channels[side_left];
        sides.right += channels[side_right];
    }
    return sides;
}

// Writes the output of the lines to the channels of one frame. Each channel
// adds the four lines of its side with the signs of another row of a
// Hadamard matrix, so that the channels have different echoes.
void play(const std::array<float, line_ms.size()>& lines, std::span<float> channels) noexcept {
    const auto [left_1, right_1, left_2, right_2, left_3, right_3, left_4, right_4] = lines;
    channels[front_left] = left_1 - left_2 + left_3 - left_4;
    channels[front_right] = right_1 - right_2 + right_3 - right_4;
    if (channels.size() > back_right) {
        channels[center] = 0.0F;
        channels[low_frequency_channel] = 0.0F;
        channels[back_left] = left_1 + left_2 - left_3 - left_4;
        channels[back_right] = right_1 + right_2 - right_3 - right_4;
    }
    if (channels.size() > side_right) {
        channels[side_left] = left_1 - left_2 - left_3 + left_4;
        channels[side_right] = right_1 - right_2 - right_3 + right_4;
    }
}

// Multiplies the lines by the Hadamard matrix of eight rows, in three steps
// of sums and differences. It mixes each line into all lines.
void mix(std::array<float, line_ms.size()>& lines) noexcept {
    const std::span<float> values(lines);
    for (std::size_t half = 1; half < values.size(); half *= 2) {
        for (std::size_t first = 0; first < values.size(); first += 2 * half) {
            for (std::size_t index = first; index < first + half; ++index) {
                const float sum = values[index] + values[index + half];
                values[index + half] = values[index] - values[index + half];
                values[index] = sum;
            }
        }
    }
}

} // namespace

std::size_t Reverb::memory_size(double sample_rate) noexcept {
    const Lengths lengths(1.0, sample_rate);
    std::size_t size = 0;
    for (const std::uint32_t line : lengths.lines) {
        size += line;
    }
    for (const std::uint32_t diffuser : lengths.diffusers) {
        size += input_count * std::size_t{diffuser};
    }
    return size + (input_count * (std::size_t{frames_of(max_pre_delay_ms, sample_rate)} + 1));
}

Reverb::Reverb(const ReverbSettings& settings, double sample_rate, std::uint32_t channel_count,
               std::span<float> memory) noexcept
    : channel_count_(channel_count), sample_rate_(sample_rate),
      decay_seconds_(settings.decay_seconds), damping_(settings.damping) {
    std::ranges::fill(memory, 0.0F);
    std::size_t used = 0;
    const auto make_ring = [&](std::uint32_t length) noexcept {
        Ring ring{.samples = memory.data() + used, .length = length, .position = 0};
        used += length;
        return ring;
    };
    const Lengths lengths(settings.room_size, sample_rate);
    // The pre-delay writes a sample before it reads one, so that it can be 0
    // frames: its ring has one frame more.
    const std::uint32_t pre_delay = frames_of(settings.pre_delay_ms, sample_rate) + 1;
    memory_frames_ = pre_delay + lengths.lines.back();
    for (const std::uint32_t length : lengths.diffusers) {
        memory_frames_ += length;
    }
    for (Input& input : inputs_) {
        input.pre_delay = make_ring(pre_delay);
        std::ranges::transform(lengths.diffusers, input.diffusers.begin(), make_ring);
    }
    std::ranges::transform(lengths.lines, lines_.begin(), make_ring);
    target_ = find_levels();
    levels_ = target_;
}

Reverb::Levels Reverb::find_levels() const noexcept {
    const double full_turn = 2.0 * std::acos(-1.0);
    constexpr double highest_part = 0.45;
    const double cosine = std::cos(full_turn * std::min(damping_hz / sample_rate_, highest_part));
    const double high_seconds = decay_seconds_ * (1.0 - (most_damping * damping_));
    Levels levels;
    const std::span<float> damping(levels.damping);
    const std::span<float> gains(levels.gains);
    double energy = 0.0;
    for (std::size_t line = 0; line < line_count; ++line) {
        const std::uint32_t length = std::span(lines_)[line].length;
        const double gain = decay_gain(length, decay_seconds_, sample_rate_);
        const double high_gain = decay_gain(length, high_seconds, sample_rate_) / gain;
        damping[line] = static_cast<float>(
            low_pass_feedback(std::clamp(high_gain, least_high_gain, 1.0), cosine));
        // The matrix of mix() makes the energy line_count times larger.
        gains[line] = static_cast<float>(gain / std::sqrt(double{line_count}));
        energy += gain * gain / double{line_count};
    }
    // An impulse of 1 on both inputs puts an energy of 1 in each line. The
    // energy that comes out of the four lines of a channel, over all passes
    // with no damping, is 4 / (1 - energy): this gain makes it 1. It is at the
    // input, so a change keeps the level of the tail that plays.
    constexpr double lines_of_channel = 4.0;
    levels.input_gain = static_cast<float>(std::sqrt((1.0 - energy) / lines_of_channel));
    return levels;
}

void Reverb::set_decay_seconds(double decay_seconds, std::uint32_t frames) noexcept {
    decay_seconds_ = decay_seconds;
    move_levels(frames);
}

void Reverb::set_damping(double damping, std::uint32_t frames) noexcept {
    damping_ = damping;
    move_levels(frames);
}

void Reverb::set_levels(double decay_seconds, double damping, std::uint32_t frames) noexcept {
    if (decay_seconds != decay_seconds_ || damping != damping_) {
        decay_seconds_ = decay_seconds;
        damping_ = damping;
        move_levels(frames);
    }
}

void Reverb::fade_in(std::uint32_t frames) noexcept {
    levels_.fade = 0.0F;
    move_levels(frames);
}

void Reverb::move_levels(std::uint32_t frames) noexcept {
    target_ = find_levels();
    frames_left_ = frames;
    const auto step = [frames](float now, float target) noexcept {
        return (target - now) / static_cast<float>(frames);
    };
    std::ranges::transform(levels_.damping, target_.damping, step_.damping.begin(), step);
    std::ranges::transform(levels_.gains, target_.gains, step_.gains.begin(), step);
    step_.input_gain = step(levels_.input_gain, target_.input_gain);
    step_.fade = step(levels_.fade, target_.fade);
}

void Reverb::step_levels() noexcept {
    --frames_left_;
    // From the target, so that the rounding errors of a long move do not add
    // up to a step at its end.
    const auto left = static_cast<float>(frames_left_);
    const auto value = [left](float target, float step) noexcept { return target - (step * left); };
    std::ranges::transform(target_.damping, step_.damping, levels_.damping.begin(), value);
    std::ranges::transform(target_.gains, step_.gains, levels_.gains.begin(), value);
    levels_.input_gain = value(target_.input_gain, step_.input_gain);
    levels_.fade = value(target_.fade, step_.fade);
}

float Reverb::diffuse(Input& input, float sample, float& written) noexcept {
    input.pre_delay.write(sample);
    written += std::abs(sample);
    float value = input.pre_delay.read();
    for (std::size_t index = 0; index < diffuser_count; ++index) {
        Ring& ring = std::span(input.diffusers)[index];
        const float gain = std::span(diffuser_gains)[index];
        const float delayed = ring.read();
        const float kept = without_tiny(value + (gain * delayed));
        ring.write(kept);
        written += std::abs(kept);
        value = delayed - (gain * kept);
    }
    return value;
}

void Reverb::process(float* frames, std::uint32_t frame_count) noexcept {
    const std::uint32_t moving = std::min(frame_count, frames_left_);
    run<true>(frames, moving);
    run<false>(frames + (std::size_t{moving} * channel_count_), frame_count - moving);
}

template <bool Moving> void Reverb::run(float* frames, std::uint32_t frame_count) noexcept {
    for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
        if constexpr (Moving) {
            step_levels();
        }
        const std::span<float> channels(frames + (std::size_t{frame} * channel_count_),
                                        channel_count_);
        const Sides input = inputs_of(channels);
        const float fade = Moving ? levels_.fade : 1.0F;
        // The sum of the sizes of all values that stay in the reverb: zero
        // only when each one is zero.
        float written = 0.0F;
        const float left =
            diffuse(inputs_[0], without_tiny(checked_input(input.left * fade)), written);
        const float right =
            diffuse(inputs_[1], without_tiny(checked_input(input.right * fade)), written);

        std::array<float, line_count> values{};
        const std::span<float> line(values);
        for (std::size_t index = 0; index < line_count; ++index) {
            line[index] = std::span(lines_)[index].read();
        }
        play(values, channels);

        for (std::size_t index = 0; index < line_count; ++index) {
            line[index] *= std::span(levels_.gains)[index];
        }
        mix(values);
        // The left input goes to the even lines, the right one to the odd
        // lines.
        const float left_part = levels_.input_gain * left;
        const float right_part = levels_.input_gain * right;
        for (std::size_t index = 0; index < line_count; index += 2) {
            line[index] += left_part;
            line[index + 1] -= right_part;
        }
        // The low-pass filter is before the line and not after it, which is
        // the same for constant levels. So a change of the damping does not
        // change the sound that is in the line.
        for (std::size_t index = 0; index < line_count; ++index) {
            float& state = std::span(damped_)[index];
            state = without_tiny(line[index] +
                                 (std::span(levels_.damping)[index] * (state - line[index])));
            std::span(lines_)[index].write(state);
            written += std::abs(state);
        }
        if (written != 0.0F) {
            frames_to_silence_ = memory_frames_;
        } else if (frames_to_silence_ > 0) {
            --frames_to_silence_;
        }
    }
}

} // namespace rakit::audio
