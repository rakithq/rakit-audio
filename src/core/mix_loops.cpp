#include "rkau_build_options.h"

#include "core/mix_loops.hpp"

#include "core/filter_math.hpp"
#include "core/mix_loops_versions.hpp"
#include "core/resampler.hpp"
#include "simd/cpu.hpp"
#include "simd/target.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio {
namespace {

void resample_plain(const float* samples, std::uint64_t position, std::uint64_t step, float gain,
                    float* out, std::uint32_t count) noexcept {
    for (std::uint32_t index = 0; index < count; ++index) {
        out[index] = resample_after_first(samples, position) * gain;
        position += step;
    }
}

template <bool LowPass>
void filter_samples(const FixedFilter& filter, double* state, float* samples,
                    std::uint32_t count) noexcept {
    // Copies, so that the writes to the samples cannot change them.
    const FixedFilter values = filter;
    std::array<double, 2> states = {state[0], state[1]};
    for (std::uint32_t index = 0; index < count; ++index) {
        samples[index] = static_cast<float>(filter_sample<LowPass>(
            values.coefficients, values.damping, states, static_cast<double>(samples[index])));
    }
    state[0] = states[0];
    state[1] = states[1];
}

void filter_plain(const FixedFilter& filter, double* state, float* samples,
                  std::uint32_t count) noexcept {
    if (filter.kind == FilterKind::low_pass) {
        filter_samples<true>(filter, state, samples, count);
    } else {
        filter_samples<false>(filter, state, samples, count);
    }
}

template <std::size_t Channels>
void pan_plain(const float* samples, const float* shares, float* out,
               std::uint32_t count) noexcept {
    // A copy, so that the writes to the frames cannot change it.
    std::array<float, Channels> share{};
    std::ranges::copy(std::span(shares, Channels), share.begin());
    for (std::uint32_t index = 0; index < count; ++index) {
        for (std::size_t channel = 0; channel < Channels; ++channel) {
            out[channel] += samples[index] * std::span(share)[channel];
        }
        out += Channels;
    }
}

void ramp_plain(const Ramp& ramp, float* samples, std::uint32_t count) noexcept {
    // A copy, so that the writes to the samples cannot change it.
    const Ramp values = ramp;
    for (std::uint32_t index = 0; index < count; ++index) {
        samples[index] *=
            ramp_value(values.start, values.end, values.left - 1 - index, values.length);
    }
}

void pan_stereo_ramp_plain(const float* samples, const Ramp* shares, float* out,
                           std::uint32_t count) noexcept {
    const Ramp left = shares[0];
    const Ramp right = shares[1];
    for (std::uint32_t index = 0; index < count; ++index) {
        out[0] +=
            samples[index] * ramp_value(left.start, left.end, left.left - 1 - index, left.length);
        out[1] += samples[index] *
                  ramp_value(right.start, right.end, right.left - 1 - index, right.length);
        out += 2;
    }
}

constexpr MixLoops plain_loops = {
    .instructions = simd::InstructionSet::plain,
    .resample = &resample_plain,
    .filter = &filter_plain,
    .ramp = &ramp_plain,
    .pan_stereo = &pan_plain<2>,
    .pan_stereo_ramp = &pan_stereo_ramp_plain,
    .pan_7_1 = &pan_plain<8>,
};

} // namespace

const MixLoops& plain_mix_loops() noexcept {
    return plain_loops;
}

const MixLoops* find_mix_loops(simd::InstructionSet instructions) noexcept {
    if (instructions == simd::InstructionSet::plain) {
        return &plain_loops;
    }
#if RKAU_SIMD && defined(RAKIT_SIMD_X64)
    if (instructions == simd::InstructionSet::sse2) {
        return &sse2_mix_loops;
    }
    if (instructions == simd::InstructionSet::avx2 && simd::has_avx2()) {
        return &avx2_mix_loops;
    }
#endif
#if RKAU_SIMD && defined(RAKIT_SIMD_ARM64)
    if (instructions == simd::InstructionSet::neon) {
        return &neon_mix_loops;
    }
#endif
    return nullptr;
}

const MixLoops& best_mix_loops() noexcept {
    for (const simd::InstructionSet instructions : simd::vector_instructions) {
        if (const MixLoops* loops = find_mix_loops(instructions)) {
            return *loops;
        }
    }
    return plain_loops;
}

} // namespace rakit::audio
