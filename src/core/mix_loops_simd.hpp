// The loops of mix_loops.hpp, written once over the operations of one set of
// SIMD instructions (src/simd/). Only the source files of the SIMD versions
// include it. It uses no inline function of another header: a function that
// this file and another one share could come from the build with more
// instructions than the processor has.
#pragma once

#include "core/filter_math.hpp"
#include "core/mix_loops.hpp"
#include "simd/cpu.hpp"
#include "simd/target.hpp"

#include <cstddef>
#include <cstdint>

namespace rakit::audio {

// The arrays are C arrays: the functions of std::array are inline functions of
// another header.
// NOLINTBEGIN(cppcoreguidelines-avoid-c-arrays,modernize-avoid-c-arrays): see above.
// NOLINTBEGIN(cppcoreguidelines-pro-bounds-array-to-pointer-decay): see above.
// NOLINTBEGIN(cppcoreguidelines-pro-bounds-constant-array-index): see above.
template <class Simd> class SimdMixLoops {
  public:
    static void resample(const float* samples, std::uint64_t position, std::uint64_t step,
                         float gain, float* out, std::uint32_t count) noexcept {
        constexpr std::uint64_t one_sample = std::uint64_t{1} << fraction_bits;
        const Floats gains = Simd::splat(gain);
        if (step == one_sample && (position & (one_sample - 1)) == 0) {
            // Each position is on a sample.
            const float* from = samples + (position >> fraction_bits) + 1;
            std::uint32_t index = 0;
            for (; index + lanes <= count; index += lanes) {
                Simd::store(out + index, Simd::load(from + index) * gains);
            }
            for (; index < count; ++index) {
                out[index] = from[index] * gain;
            }
            return;
        }
        // The fractions move on in a vector: a load of a vector right after
        // writes of its lanes one by one is slow.
        alignas(alignment) std::uint32_t first_fractions[lanes];
        for (std::uint32_t lane = 0; lane < lanes; ++lane) {
            first_fractions[lane] = static_cast<std::uint32_t>(position + (lane * step));
        }
        Integers fractions = Simd::load(first_fractions);
        const Integers fraction_steps = Simd::splat(static_cast<std::uint32_t>(lanes * step));
        const float* starts[lanes];
        std::uint32_t index = 0;
        for (; index + lanes <= count; index += lanes) {
            for (std::uint32_t lane = 0; lane < lanes; ++lane) {
                starts[lane] = samples + (position >> fraction_bits);
                position += step;
            }
            Simd::store(out + index, curve(starts, Simd::fraction(fractions)) * gains);
            fractions = fractions + fraction_steps;
        }
        if (index == count) {
            return;
        }
        // The lanes after the last sample read the last position again.
        for (std::uint32_t lane = 0; lane < lanes; ++lane) {
            starts[lane] = samples + (position >> fraction_bits);
            position += index + lane + 1 < count ? step : 0;
        }
        alignas(alignment) float rest[lanes];
        Simd::store(rest, curve(starts, Simd::fraction(fractions)) * gains);
        for (std::uint32_t lane = 0; index + lane < count; ++lane) {
            out[index + lane] = rest[lane];
        }
    }

    static void filter(const FixedFilter& filter, double* state, float* samples,
                       std::uint32_t count) noexcept {
        // The preparation of the blocks takes about as long as 16 samples in
        // the plain loop.
        constexpr std::uint32_t least_blocks = 4;
        const std::uint32_t in_blocks = count < least_blocks * block ? 0 : count - (count % block);
        if (in_blocks > 0) {
            const BlockFilter blocks(filter);
            blocks.run(state, samples, in_blocks);
        }
        plain_mix_loops().filter(filter, state, samples + in_blocks, count - in_blocks);
    }

    static void ramp(const Ramp& ramp, float* samples, std::uint32_t count) noexcept {
        RampLanes values(ramp);
        std::uint32_t index = 0;
        for (; index + lanes <= count; index += lanes) {
            Simd::store(samples + index, Simd::load(samples + index) * values.next());
        }
        if (index < count) {
            alignas(alignment) float rest[lanes];
            Simd::store(rest, values.next());
            for (std::uint32_t lane = 0; index + lane < count; ++lane) {
                samples[index + lane] *= rest[lane];
            }
        }
    }

    static void pan_stereo(const float* samples, const float* shares, float* out,
                           std::uint32_t count) noexcept {
        const float left = shares[0];
        const float right = shares[1];
        const Floats left_shares = Simd::splat(left);
        const Floats right_shares = Simd::splat(right);
        std::uint32_t index = 0;
        for (; index + lanes <= count; index += lanes) {
            const Floats values = Simd::load(samples + index);
            Simd::add_interleaved(out, values * left_shares, values * right_shares);
            out += std::size_t{2} * lanes;
        }
        for (; index < count; ++index) {
            out[0] += samples[index] * left;
            out[1] += samples[index] * right;
            out += 2;
        }
    }

    static void pan_stereo_ramp(const float* samples, const Ramp* shares, float* out,
                                std::uint32_t count) noexcept {
        RampLanes left(shares[0]);
        RampLanes right(shares[1]);
        std::uint32_t index = 0;
        for (; index + lanes <= count; index += lanes) {
            const Floats values = Simd::load(samples + index);
            Simd::add_interleaved(out, values * left.next(), values * right.next());
            out += std::size_t{2} * lanes;
        }
        if (index < count) {
            alignas(alignment) float left_rest[lanes];
            alignas(alignment) float right_rest[lanes];
            Simd::store(left_rest, left.next());
            Simd::store(right_rest, right.next());
            for (std::uint32_t lane = 0; index + lane < count; ++lane) {
                out[0] += samples[index + lane] * left_rest[lane];
                out[1] += samples[index + lane] * right_rest[lane];
                out += 2;
            }
        }
    }

    static void pan_7_1(const float* samples, const float* shares, float* out,
                        std::uint32_t count) noexcept {
        constexpr std::uint32_t channels = 8;
        constexpr std::uint32_t parts = channels / lanes;
        Floats part_shares[parts];
        for (std::uint32_t part = 0; part < parts; ++part) {
            part_shares[part] = Simd::load(shares + (std::size_t{part} * lanes));
        }
        for (std::uint32_t index = 0; index < count; ++index) {
            const Floats value = Simd::splat(samples[index]);
            for (std::uint32_t part = 0; part < parts; ++part) {
                float* channel = out + (std::size_t{part} * lanes);
                Simd::store(channel, Simd::load(channel) + (value * part_shares[part]));
            }
            out += channels;
        }
    }

  private:
    using Floats = Simd::Floats;
    using Doubles = Simd::Doubles;
    using Integers = Simd::Integers;

    static constexpr std::uint32_t lanes = Simd::float_lanes;
    static constexpr std::size_t alignment = 32;
    static constexpr unsigned fraction_bits = 32;
    // The samples that the filter computes at once.
    static constexpr std::uint32_t block = 8;

    // The values of a ramp for the next `lanes` frames, again and again.
    class RampLanes {
      public:
        explicit RAKIT_SIMD_INLINE RampLanes(const Ramp& ramp) noexcept
            : end_(Simd::splat(ramp.end)),
              slope_(Simd::splat((ramp.start - ramp.end) / static_cast<float>(ramp.length))),
              left_(first_left(ramp)) {}

        RAKIT_SIMD_INLINE Floats next() noexcept {
            const Floats values = end_ + (slope_ * left_);
            left_ = left_ - Simd::splat(static_cast<float>(lanes));
            return values;
        }

      private:
        static RAKIT_SIMD_INLINE Floats first_left(const Ramp& ramp) noexcept {
            alignas(alignment) float left[lanes];
            for (std::uint32_t lane = 0; lane < lanes; ++lane) {
                // Below 0 only after the last frame, in lanes with no frame.
                left[lane] = static_cast<float>(static_cast<std::int32_t>(ramp.left - 1 - lane));
            }
            return Simd::load(left);
        }

        Floats end_;
        Floats slope_;
        // The frames left after the frame of each lane.
        Floats left_;
    };

    // hermite() (resampler.hpp) for the 4 samples at each of `starts`.
    static RAKIT_SIMD_INLINE Floats curve(const float* const* starts, Floats fraction) noexcept {
        Floats before;
        Floats now;
        Floats next;
        Floats after;
        Simd::load_columns(starts, before, now, next, after);
        const Floats half = Simd::splat(0.5F);
        const Floats linear = half * (next - before);
        const Floats square =
            before - (Simd::splat(2.5F) * now) + (Simd::splat(2.0F) * next) - (half * after);
        const Floats cube = (half * (after - before)) + (Simd::splat(1.5F) * (now - next));
        return (((((cube * fraction) + square) * fraction) + linear) * fraction) + now;
    }

    // The filter for a block of samples at once. In the loop sample by sample,
    // each output waits for the state of the one before. But the filter is
    // linear, so each output is a sum with fixed weights: of the state at the
    // start of the block, and of the inputs up to its own one.
    class BlockFilter {
      public:
        explicit BlockFilter(const FixedFilter& filter) noexcept {
            const FilterCoefficients values = filter.coefficients;
            const double damping = filter.damping;
            // One step of the plain loop (filter_sample()) as weights: of the
            // state and of the input, in the next state and in the output.
            const double state_state[2][2] = {
                {(2.0 * values.a1) - 1.0, -2.0 * values.a2},
                {2.0 * values.a2, 1.0 - (2.0 * values.a3)},
            };
            const double state_input[2] = {2.0 * values.a2, 2.0 * values.a3};
            double output_state[2] = {values.a2, 1.0 - values.a3};
            double output_input = values.a3;
            if (filter.kind == FilterKind::high_pass) {
                output_state[0] = -(damping * values.a1) - values.a2;
                output_state[1] = (damping * values.a2) - (1.0 - values.a3);
                output_input = 1.0 - (damping * values.a2) - values.a3;
            }
            // More steps are products with state_state.
            double row[2] = {output_state[0], output_state[1]};
            double column[2] = {state_input[0], state_input[1]};
            double power[2][2] = {{1.0, 0.0}, {0.0, 1.0}};
            for (std::uint32_t step = 0; step < block; ++step) {
                input_weights_[block + step] = output_input;
                output_input = (row[0] * state_input[0]) + (row[1] * state_input[1]);
                state_weights_[0][step] = row[0];
                state_weights_[1][step] = row[1];
                const double row_0 = row[0];
                row[0] = (row_0 * state_state[0][0]) + (row[1] * state_state[1][0]);
                row[1] = (row_0 * state_state[0][1]) + (row[1] * state_state[1][1]);
                // The last input of a block is one step away from its end.
                next_input_weights_[0][block - 1 - step] = column[0];
                next_input_weights_[1][block - 1 - step] = column[1];
                const double column_0 = column[0];
                column[0] = (state_state[0][0] * column_0) + (state_state[0][1] * column[1]);
                column[1] = (state_state[1][0] * column_0) + (state_state[1][1] * column[1]);
                for (double (&line)[2] : power) {
                    const double line_0 = line[0];
                    line[0] = (line_0 * state_state[0][0]) + (line[1] * state_state[1][0]);
                    line[1] = (line_0 * state_state[0][1]) + (line[1] * state_state[1][1]);
                }
            }
            for (std::uint32_t line = 0; line < 2; ++line) {
                next_state_weights_[line][0] = power[line][0];
                next_state_weights_[line][1] = power[line][1];
            }
        }

        // Filters `count` samples, a multiple of `block`.
        void run(double* state, float* samples, std::uint32_t count) const noexcept {
            constexpr std::uint32_t width = Simd::double_lanes;
            double state_0 = state[0];
            double state_1 = state[1];
            for (std::uint32_t start = 0; start < count; start += block) {
                float* const values = samples + start;
                alignas(alignment) double inputs[block];
                for (std::uint32_t first = 0; first < block; first += width) {
                    Simd::store(inputs + first, Simd::load_widened(values + first));
                }
                const Doubles states_0 = Simd::splat(state_0);
                const Doubles states_1 = Simd::splat(state_1);
                for (std::uint32_t first = 0; first < block; first += width) {
                    Doubles output =
                        Simd::multiply_add(states_0, Simd::load(state_weights_[0] + first),
                                           states_1 * Simd::load(state_weights_[1] + first));
                    // The weight of a later input is 0.
                    for (std::uint32_t input = 0; input < first + width; ++input) {
                        output = Simd::multiply_add(
                            Simd::splat(inputs[input]),
                            Simd::load(input_weights_ + block + first - input), output);
                    }
                    Simd::store_narrowed(values + first, output);
                }
                Doubles next_0 = Simd::load(inputs) * Simd::load(next_input_weights_[0]);
                Doubles next_1 = Simd::load(inputs) * Simd::load(next_input_weights_[1]);
                for (std::uint32_t first = width; first < block; first += width) {
                    const Doubles input = Simd::load(inputs + first);
                    next_0 = Simd::multiply_add(input, Simd::load(next_input_weights_[0] + first),
                                                next_0);
                    next_1 = Simd::multiply_add(input, Simd::load(next_input_weights_[1] + first),
                                                next_1);
                }
                const double old_state_0 = state_0;
                state_0 = (next_state_weights_[0][0] * old_state_0) +
                          (next_state_weights_[0][1] * state_1) + Simd::sum(next_0);
                state_1 = (next_state_weights_[1][0] * old_state_0) +
                          (next_state_weights_[1][1] * state_1) + Simd::sum(next_1);
            }
            state[0] = state_0;
            state[1] = state_1;
        }

      private:
        // The weight of each of the two states in each output.
        alignas(alignment) double state_weights_[2][block] = {};
        // The weight of an input in the output `n` samples later, at block + n:
        // 0 before the input.
        alignas(alignment) double input_weights_[std::size_t{2} * block] = {};
        // The weights of the inputs and of the states in the next states.
        alignas(alignment) double next_input_weights_[2][block] = {};
        double next_state_weights_[2][2] = {};
    };
};
// NOLINTEND(cppcoreguidelines-pro-bounds-constant-array-index)
// NOLINTEND(cppcoreguidelines-pro-bounds-array-to-pointer-decay)
// NOLINTEND(cppcoreguidelines-avoid-c-arrays,modernize-avoid-c-arrays)

// The loops over the operations `Simd`.
template <class Simd>
constexpr MixLoops simd_mix_loops(simd::InstructionSet instructions) noexcept {
    return MixLoops{
        .instructions = instructions,
        .resample = &SimdMixLoops<Simd>::resample,
        .filter = &SimdMixLoops<Simd>::filter,
        .ramp = &SimdMixLoops<Simd>::ramp,
        .pan_stereo = &SimdMixLoops<Simd>::pan_stereo,
        .pan_stereo_ramp = &SimdMixLoops<Simd>::pan_stereo_ramp,
        .pan_7_1 = &SimdMixLoops<Simd>::pan_7_1,
    };
}

} // namespace rakit::audio
