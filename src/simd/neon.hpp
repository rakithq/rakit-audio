// The operations of the SIMD loops with NEON of ARM64: 4 floats or 2 doubles at
// once. sse2.hpp tells what each operation does.
#pragma once

// NOLINTNEXTLINE(misc-include-cleaner): the check runs on x64 only.
#include "simd/target.hpp"

#ifdef RAKIT_SIMD_ARM64

#include <arm_neon.h>
#include <cstdint>

// NOLINTBEGIN(portability-simd-intrinsics): this layer is the one place for them.

namespace rakit::simd {

struct Neon {
    static constexpr std::uint32_t float_lanes = 4;
    static constexpr std::uint32_t double_lanes = 2;

    // Types of their own: for some compilers, all vector types of NEON are the
    // same type.
    struct Floats {
        float32x4_t lanes;
        friend RAKIT_SIMD_INLINE Floats operator+(Floats left, Floats right) noexcept {
            return {vaddq_f32(left.lanes, right.lanes)};
        }
        friend RAKIT_SIMD_INLINE Floats operator-(Floats left, Floats right) noexcept {
            return {vsubq_f32(left.lanes, right.lanes)};
        }
        friend RAKIT_SIMD_INLINE Floats operator*(Floats left, Floats right) noexcept {
            return {vmulq_f32(left.lanes, right.lanes)};
        }
        friend RAKIT_SIMD_INLINE Floats operator-(Floats value) noexcept {
            return {vnegq_f32(value.lanes)};
        }
    };
    struct Doubles {
        float64x2_t lanes;
        friend RAKIT_SIMD_INLINE Doubles operator+(Doubles left, Doubles right) noexcept {
            return {vaddq_f64(left.lanes, right.lanes)};
        }
        friend RAKIT_SIMD_INLINE Doubles operator*(Doubles left, Doubles right) noexcept {
            return {vmulq_f64(left.lanes, right.lanes)};
        }
    };
    struct Integers {
        uint32x4_t lanes;
        friend RAKIT_SIMD_INLINE Integers operator+(Integers left, Integers right) noexcept {
            return {vaddq_u32(left.lanes, right.lanes)};
        }
    };

    static RAKIT_SIMD_INLINE Floats splat(float value) noexcept { return {vdupq_n_f32(value)}; }
    static RAKIT_SIMD_INLINE Doubles splat(double value) noexcept { return {vdupq_n_f64(value)}; }
    static RAKIT_SIMD_INLINE Integers splat(std::uint32_t value) noexcept {
        return {vdupq_n_u32(value)};
    }
    static RAKIT_SIMD_INLINE Floats load(const float* from) noexcept { return {vld1q_f32(from)}; }
    static RAKIT_SIMD_INLINE Doubles load(const double* from) noexcept { return {vld1q_f64(from)}; }
    static RAKIT_SIMD_INLINE Integers load(const std::uint32_t* from) noexcept {
        return {vld1q_u32(from)};
    }
    static RAKIT_SIMD_INLINE void store(float* out, Floats value) noexcept {
        vst1q_f32(out, value.lanes);
    }
    static RAKIT_SIMD_INLINE void store(double* out, Doubles value) noexcept {
        vst1q_f64(out, value.lanes);
    }

    static RAKIT_SIMD_INLINE Floats multiply_add(Floats left, Floats right, Floats sum) noexcept {
        return {vfmaq_f32(sum.lanes, left.lanes, right.lanes)};
    }
    static RAKIT_SIMD_INLINE Floats subtract_product(Floats value, Floats left,
                                                     Floats right) noexcept {
        return {vfmsq_f32(value.lanes, left.lanes, right.lanes)};
    }
    static RAKIT_SIMD_INLINE Doubles multiply_add(Doubles left, Doubles right,
                                                  Doubles sum) noexcept {
        return {vfmaq_f64(sum.lanes, left.lanes, right.lanes)};
    }
    static RAKIT_SIMD_INLINE double sum(Doubles value) noexcept { return vaddvq_f64(value.lanes); }
    static RAKIT_SIMD_INLINE Doubles load_widened(const float* from) noexcept {
        return {vcvt_f64_f32(vld1_f32(from))};
    }
    static RAKIT_SIMD_INLINE void store_narrowed(float* out, Doubles value) noexcept {
        vst1_f32(out, vcvt_f32_f64(value.lanes));
    }
    static RAKIT_SIMD_INLINE Floats fraction(Integers value) noexcept {
        // A conversion of a fixed-point number with 32 bits after the point.
        constexpr int fraction_bits = 32;
        return {vcvtq_n_f32_u32(value.lanes, fraction_bits)};
    }
    static RAKIT_SIMD_INLINE void load_columns(const float* const* from, Floats& first,
                                               Floats& second, Floats& third,
                                               Floats& fourth) noexcept {
        const float32x4_t row_0 = vld1q_f32(from[0]);
        const float32x4_t row_1 = vld1q_f32(from[1]);
        const float32x4_t row_2 = vld1q_f32(from[2]);
        const float32x4_t row_3 = vld1q_f32(from[3]);
        const float32x4_t even_low = vzip1q_f32(row_0, row_2);
        const float32x4_t even_high = vzip2q_f32(row_0, row_2);
        const float32x4_t odd_low = vzip1q_f32(row_1, row_3);
        const float32x4_t odd_high = vzip2q_f32(row_1, row_3);
        first.lanes = vzip1q_f32(even_low, odd_low);
        second.lanes = vzip2q_f32(even_low, odd_low);
        third.lanes = vzip1q_f32(even_high, odd_high);
        fourth.lanes = vzip2q_f32(even_high, odd_high);
    }
    static RAKIT_SIMD_INLINE Floats reversed(Floats value) noexcept {
        const float32x4_t pairs = vrev64q_f32(value.lanes);
        return {vextq_f32(pairs, pairs, 2)};
    }
    static RAKIT_SIMD_INLINE Floats load_even(const float* from) noexcept {
        return {vuzp1q_f32(vld1q_f32(from), vld1q_f32(from + float_lanes))};
    }
    static RAKIT_SIMD_INLINE Floats load_odd(const float* from) noexcept {
        return {vuzp2q_f32(vld1q_f32(from), vld1q_f32(from + float_lanes))};
    }
    static RAKIT_SIMD_INLINE void store_interleaved(float* out, Floats left,
                                                    Floats right) noexcept {
        // vst2q_f32 can be a macro, so its arguments have no commas.
        const float32x4x2_t both = {{left.lanes, right.lanes}};
        vst2q_f32(out, both);
    }
    static RAKIT_SIMD_INLINE void store_interleaved(float* out, Floats first, Floats second,
                                                    Floats third, Floats fourth) noexcept {
        const float32x4x4_t all = {{first.lanes, second.lanes, third.lanes, fourth.lanes}};
        vst4q_f32(out, all);
    }
    static RAKIT_SIMD_INLINE void add_interleaved(float* out, Floats left, Floats right) noexcept {
        store(out, load(out) + Floats{vzip1q_f32(left.lanes, right.lanes)});
        store(out + float_lanes,
              load(out + float_lanes) + Floats{vzip2q_f32(left.lanes, right.lanes)});
    }
};

} // namespace rakit::simd

// NOLINTEND(portability-simd-intrinsics)

#endif
