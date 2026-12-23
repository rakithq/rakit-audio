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
    // The frames up to the end of a pass: all frames, or up to the loop end.
    std::size_t frame_count = 0;
    std::uint32_t channel_count = 1;
    // Where a loop goes back to, and the first frame of the pass that plays:
    // 0, then loop_start.
    std::size_t loop_start = 0;
    std::size_t pass_start = 0;
    // Other music starts after the last frame: that frame is also the value
    // after it, not silence or the start of the loop.
    bool holds_end = false;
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

// The part of `position` between two frames, from 0 to 1.
[[nodiscard]] inline float fraction_of(std::uint64_t position) noexcept {
    constexpr float fraction_scale = 1.0F / 4294967296.0F;
    return static_cast<float>(position & position_fraction_mask) * fraction_scale;
}

// The value of the samples of one channel at `position`, which counts from the
// second one of `samples`. All four samples that the curve reads must be there.
[[nodiscard]] inline float resample_after_first(const float* samples,
                                                std::uint64_t position) noexcept {
    const float* first = samples + (position >> position_fraction_bits);
    // On a sample, as for a sound at the output rate with no pitch.
    return (position & position_fraction_mask) == 0
               ? first[1]
               : hermite(first[0], first[1], first[2], first[3], fraction_of(position));
}

// The frame of `samples` at `position`, for a sound with `Channels` (1 or 2)
// channels, where all four frames that the curve reads are inside the pass. A
// mono sound gives the same value on the left and the right.
template <std::uint32_t Channels>
[[nodiscard]] inline StereoFrame resample_inside(const float* samples,
                                                 std::uint64_t position) noexcept {
    static_assert(Channels == 1 || Channels == 2);
    // The samples of one frame.
    constexpr std::size_t stride = Channels;
    const std::size_t index = position >> position_fraction_bits;
    const float* first = samples + ((index - 1) * stride);
    // The right channel, or the left one again for a mono sound.
    const float* first_right = first + stride - 1;
    if ((position & position_fraction_mask) == 0) {
        // On a frame, as for a sound at the output rate with no pitch.
        return StereoFrame{.left = first[stride], .right = first_right[stride]};
    }
    const float fraction = fraction_of(position);
    const float left =
        hermite(first[0], first[stride], first[2 * stride], first[3 * stride], fraction);
    if constexpr (Channels == 1) {
        return StereoFrame{.left = left, .right = left};
    } else {
        return StereoFrame{
            .left = left,
            .right = hermite(first_right[0], first_right[stride], first_right[2 * stride],
                             first_right[3 * stride], fraction),
        };
    }
}

// The frame of `sound` at `position`, for a sound with `Channels` (1 or 2)
// channels. The frames before the first one and after the last one are 0,
// or, for a loop, the frames from the other end of the loop; the first pass
// of a loop that starts later in the sound has no frame before it. For a
// loop, the frame of `position` must be inside the pass. A mono sound gives
// the same value on the left and the right.
template <std::uint32_t Channels>
[[nodiscard]] inline StereoFrame resample_channels(const SoundFrames& sound, std::uint64_t position,
                                                   bool loop) noexcept {
    const std::size_t count = sound.frame_count;
    const std::size_t index = position >> position_fraction_bits;
    if (index + 2 < count && index > sound.pass_start) {
        return resample_inside<Channels>(sound.samples, position);
    }
    // The samples of one frame.
    constexpr std::size_t stride = Channels;
    const float* samples = sound.samples;
    const float fraction = fraction_of(position);
    // The sample of `channel` at frame index + offset (offset -1 to 2).
    const auto sample_at = [&](std::size_t channel, int offset) noexcept {
        if (offset < 0 && index == sound.pass_start) {
            return loop && sound.pass_start == sound.loop_start
                       ? samples[((count - 1) * stride) + channel]
                       : 0.0F;
        }
        // The frame number moved up by 1, so that it never goes below 0.
        const std::size_t frame = index + static_cast<std::size_t>(offset + 1);
        if (frame <= count) {
            return samples[((frame - 1) * stride) + channel];
        }
        if (sound.holds_end) {
            return samples[((count - 1) * stride) + channel];
        }
        if (!loop) {
            return 0.0F;
        }
        const std::size_t over = (frame - 1 - count) % (count - sound.loop_start);
        return samples[((sound.loop_start + over) * stride) + channel];
    };
    const auto channel_value = [&](std::size_t channel) noexcept {
        return hermite(sample_at(channel, -1), sample_at(channel, 0), sample_at(channel, 1),
                       sample_at(channel, 2), fraction);
    };
    const float left = channel_value(0);
    return StereoFrame{.left = left, .right = Channels == 2 ? channel_value(1) : left};
}

// The frame of `sound` at `position`, as resample_channels() gives it.
[[nodiscard]] inline StereoFrame resample(const SoundFrames& sound, std::uint64_t position,
                                          bool loop) noexcept {
    return sound.channel_count == 2 ? resample_channels<2>(sound, position, loop)
                                    : resample_channels<1>(sound, position, loop);
}

} // namespace rakit::audio
