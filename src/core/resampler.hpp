// The resampler: reads the frames of a sound at a play position between two
// frames. It is the one resampler for pitch changes and for files with
// another sample rate than the output. A benchmark chose 4-point, 3rd-order
// Hermite interpolation (docs/benchmarks.md, "Resampler choice").
#pragma once

#include <cstddef>
#include <cstdint>

namespace rakit::audio {

// A play position in frames of a sound: a 32.32 fixed-point number.
constexpr unsigned position_fraction_bits = 32;
constexpr std::uint64_t position_fraction_mask = (std::uint64_t{1} << position_fraction_bits) - 1;

// The frames of a sound: interleaved, 1 or 2 channels.
struct SoundFrames {
    const float* samples = nullptr;
    std::size_t frame_count = 0;
    std::uint32_t channel_count = 1;
};

struct StereoFrame {
    float left = 0.0F;
    float right = 0.0F;
};

// The value at `fraction` (0 to 1) of the way from `now` to `next` on the
// 4-point, 3rd-order Hermite curve (the x-form of Olli Niemitalo,
// "Polynomial Interpolators for High-Quality Resampling of Oversampled
// Audio", 2001). At fraction 0, it is `now`.
[[nodiscard]] inline float hermite(float before, float now, float next, float after,
                                   float fraction) noexcept {
    constexpr float half = 0.5F;
    constexpr float two_and_half = 2.5F;
    constexpr float one_and_half = 1.5F;
    const float linear = half * (next - before);
    const float square = before - (two_and_half * now) + (2.0F * next) - (half * after);
    const float cube = (half * (after - before)) + (one_and_half * (now - next));
    return (((((cube * fraction) + square) * fraction) + linear) * fraction) + now;
}

// The frame of `sound` at `position`. The frames before the first one and
// after the last one are 0, or, for a loop, the frames from the other end.
// For a loop, the frame of `position` must be inside the sound. A mono sound
// gives the same value on the left and the right.
[[nodiscard]] inline StereoFrame resample(const SoundFrames& sound, std::uint64_t position,
                                          bool loop) noexcept {
    constexpr float fraction_scale = 1.0F / 4294967296.0F;
    const std::size_t count = sound.frame_count;
    const std::size_t index = position >> position_fraction_bits;
    const float fraction = static_cast<float>(position & position_fraction_mask) * fraction_scale;
    const std::size_t channels = sound.channel_count;
    const float* samples = sound.samples;
    // The sample of `channel` at frame index + offset (offset -1 to 2).
    const auto sample_at = [&](std::size_t channel, int offset) noexcept {
        // The frame number moved up by `count`, so that it never goes
        // below 0.
        const std::size_t frame = index + count - 1 + static_cast<std::size_t>(offset + 1);
        if (frame >= count && frame < 2 * count) {
            return samples[((frame - count) * channels) + channel];
        }
        if (!loop) {
            return 0.0F;
        }
        return samples[((frame % count) * channels) + channel];
    };
    const auto channel_value = [&](std::size_t channel) noexcept {
        if (index >= 1 && index + 2 < count) {
            // All four frames are inside the sound: the fast path.
            const float* first = samples + ((index - 1) * channels) + channel;
            return hermite(first[0], first[channels], first[2 * channels], first[3 * channels],
                           fraction);
        }
        return hermite(sample_at(channel, -1), sample_at(channel, 0), sample_at(channel, 1),
                       sample_at(channel, 2), fraction);
    };
    const float left = channel_value(0);
    return StereoFrame{.left = left, .right = channels == 2 ? channel_value(1) : left};
}

} // namespace rakit::audio
