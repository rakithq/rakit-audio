// The loops of the mixer that work on many samples of one channel: the
// resampler, the filter of a voice and the pans. There is one version of them
// for each set of SIMD instructions, and a plain one, which tells what the
// other ones must compute (docs/adr/0026-own-simd-layer.md).
#pragma once

#include "core/filter_math.hpp"

#include <cstdint>

namespace rakit::audio {

// A filter whose cutoff does not move.
struct FixedFilter {
    FilterCoefficients coefficients;
    // The damping 1 / Q.
    double damping = 0.0;
    FilterKind kind = FilterKind::low_pass;
};

// A straight ramp over `length` frames with `left` frames left: the next frame
// has the value for left - 1, and the last one has the value `end`.
struct Ramp {
    float start = 1.0F;
    float end = 1.0F;
    std::uint32_t left = 0;
    std::uint32_t length = 1;
};

// The value of a ramp from `start` to `end` over `length` frames, 1 or more,
// with `left` frames left: `end` when none are left.
[[nodiscard]] inline float ramp_value(float start, float end, std::uint32_t left,
                                      std::uint32_t length) noexcept {
    return end + ((start - end) * static_cast<float>(left) / static_cast<float>(length));
}

enum class MixLoopsVersion : std::uint8_t {
    plain,
    // The base of each x64 processor.
    sse2,
    // AVX2 and FMA, which most x64 processors since 2013 have.
    avx2,
    // The base of each ARM64 processor.
    neon,
};

struct MixLoops {
    MixLoopsVersion version;
    // Writes `count` samples of a sound to `out`, times `gain`: the curve of
    // the resampler (hermite()) at `position`, `position` + `step` and so on.
    // The positions are 32.32 fixed-point numbers that count from the second
    // sample of `samples`, and all samples that the curve reads must be there.
    void (*resample)(const float* samples, std::uint64_t position, std::uint64_t step, float gain,
                     float* out, std::uint32_t count) noexcept;
    // Filters `count` samples in place, and moves the two integrator states at
    // `state` on.
    void (*filter)(const FixedFilter& filter, double* state, float* samples,
                   std::uint32_t count) noexcept;
    // Multiplies `count` samples, at most the frames left of `ramp`, by it.
    void (*ramp)(const Ramp& ramp, float* samples, std::uint32_t count) noexcept;
    // Adds `count` samples to the channels of the interleaved frames `out`,
    // each channel with its share.
    void (*pan_stereo)(const float* samples, const float* shares, float* out,
                       std::uint32_t count) noexcept;
    // The same with a ramp for each of the 2 shares. At least `count` frames of
    // each ramp are left.
    void (*pan_stereo_ramp)(const float* samples, const Ramp* shares, float* out,
                            std::uint32_t count) noexcept;
    void (*pan_7_1)(const float* samples, const float* shares, float* out,
                    std::uint32_t count) noexcept;
};

// The plain version. It runs on each processor.
[[nodiscard]] const MixLoops& plain_mix_loops() noexcept;

// The loops of `version`, or null when this build or this processor does not
// have them.
[[nodiscard]] const MixLoops* find_mix_loops(MixLoopsVersion version) noexcept;

// The fastest loops that this build and this processor have.
[[nodiscard]] const MixLoops& best_mix_loops() noexcept;

} // namespace rakit::audio
