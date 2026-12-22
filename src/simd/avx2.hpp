// The operations of the SIMD loops with AVX2 and FMA: 8 floats or 4 doubles at
// once. sse2.hpp tells what each operation does.
//
// Only a program that checked has_avx2() (cpu.hpp) can call this code, and a
// loop over this type needs RAKIT_SIMD_AVX2_BEGIN (target.hpp).
#pragma once

#include "simd/target.hpp"

#ifdef RAKIT_SIMD_X64

#include <cstddef>
#include <cstdint>
#include <immintrin.h>

RAKIT_SIMD_AVX2_BEGIN

// NOLINTBEGIN(portability-simd-intrinsics): this layer is the one place for them.

namespace rakit::simd {

struct Avx2 {
    static constexpr std::uint32_t float_lanes = 8;
    static constexpr std::uint32_t double_lanes = 4;

    struct Floats {
        __m256 lanes;
        friend RAKIT_SIMD_INLINE Floats operator+(Floats left, Floats right) noexcept {
            return {_mm256_add_ps(left.lanes, right.lanes)};
        }
        friend RAKIT_SIMD_INLINE Floats operator-(Floats left, Floats right) noexcept {
            return {_mm256_sub_ps(left.lanes, right.lanes)};
        }
        friend RAKIT_SIMD_INLINE Floats operator*(Floats left, Floats right) noexcept {
            return {_mm256_mul_ps(left.lanes, right.lanes)};
        }
        friend RAKIT_SIMD_INLINE Floats operator-(Floats value) noexcept {
            return {_mm256_xor_ps(value.lanes, _mm256_set1_ps(-0.0F))};
        }
    };
    struct Doubles {
        __m256d lanes;
        friend RAKIT_SIMD_INLINE Doubles operator+(Doubles left, Doubles right) noexcept {
            return {_mm256_add_pd(left.lanes, right.lanes)};
        }
        friend RAKIT_SIMD_INLINE Doubles operator*(Doubles left, Doubles right) noexcept {
            return {_mm256_mul_pd(left.lanes, right.lanes)};
        }
    };
    struct Integers {
        __m256i lanes;
        friend RAKIT_SIMD_INLINE Integers operator+(Integers left, Integers right) noexcept {
            return {_mm256_add_epi32(left.lanes, right.lanes)};
        }
    };

    static RAKIT_SIMD_INLINE Floats splat(float value) noexcept { return {_mm256_set1_ps(value)}; }
    static RAKIT_SIMD_INLINE Doubles splat(double value) noexcept {
        return {_mm256_set1_pd(value)};
    }
    static RAKIT_SIMD_INLINE Integers splat(std::uint32_t value) noexcept {
        return {_mm256_set1_epi32(static_cast<int>(value))};
    }
    static RAKIT_SIMD_INLINE Floats load(const float* from) noexcept {
        return {_mm256_loadu_ps(from)};
    }
    static RAKIT_SIMD_INLINE Doubles load(const double* from) noexcept {
        return {_mm256_loadu_pd(from)};
    }
    static RAKIT_SIMD_INLINE Integers load(const std::uint32_t* from) noexcept {
        return {_mm256_loadu_si256(reinterpret_cast<const __m256i*>(from))};
    }
    static RAKIT_SIMD_INLINE void store(float* out, Floats value) noexcept {
        _mm256_storeu_ps(out, value.lanes);
    }
    static RAKIT_SIMD_INLINE void store(double* out, Doubles value) noexcept {
        _mm256_storeu_pd(out, value.lanes);
    }

    static RAKIT_SIMD_INLINE Floats multiply_add(Floats left, Floats right, Floats sum) noexcept {
        return {_mm256_fmadd_ps(left.lanes, right.lanes, sum.lanes)};
    }
    static RAKIT_SIMD_INLINE Floats subtract_product(Floats value, Floats left,
                                                     Floats right) noexcept {
        return {_mm256_fnmadd_ps(left.lanes, right.lanes, value.lanes)};
    }
    static RAKIT_SIMD_INLINE Doubles multiply_add(Doubles left, Doubles right,
                                                  Doubles sum) noexcept {
        return {_mm256_fmadd_pd(left.lanes, right.lanes, sum.lanes)};
    }
    static RAKIT_SIMD_INLINE double sum(Doubles value) noexcept {
        const __m128d half =
            _mm_add_pd(_mm256_castpd256_pd128(value.lanes), _mm256_extractf128_pd(value.lanes, 1));
        return _mm_cvtsd_f64(_mm_add_sd(half, _mm_unpackhi_pd(half, half)));
    }
    static RAKIT_SIMD_INLINE Doubles load_widened(const float* from) noexcept {
        return {_mm256_cvtps_pd(_mm_loadu_ps(from))};
    }
    static RAKIT_SIMD_INLINE void store_narrowed(float* out, Doubles value) noexcept {
        _mm_storeu_ps(out, _mm256_cvtpd_ps(value.lanes));
    }
    static RAKIT_SIMD_INLINE Floats fraction(Integers value) noexcept {
        constexpr int half_bits = 16;
        constexpr float high_scale = 1.0F / 65536.0F;
        constexpr float low_scale = 1.0F / 4294967296.0F;
        const Floats low = {
            _mm256_cvtepi32_ps(_mm256_and_si256(value.lanes, _mm256_set1_epi32(0xFFFF))),
        };
        const Floats high = {_mm256_cvtepi32_ps(_mm256_srli_epi32(value.lanes, half_bits))};
        return (high * splat(high_scale)) + (low * splat(low_scale));
    }
    static RAKIT_SIMD_INLINE void load_columns(const float* const* from, Floats& first,
                                               Floats& second, Floats& third,
                                               Floats& fourth) noexcept {
        // The addresses 0 to 3 in the low halves and 4 to 7 in the high ones,
        // then a transpose of 4 by 4 floats in each half.
        const __m256 row_0 = load_halves(from[0], from[4]);
        const __m256 row_1 = load_halves(from[1], from[5]);
        const __m256 row_2 = load_halves(from[2], from[6]);
        const __m256 row_3 = load_halves(from[3], from[7]);
        first.lanes = row_0;
        second.lanes = row_1;
        third.lanes = row_2;
        fourth.lanes = row_3;
        transpose_halves(first, second, third, fourth);
    }
    static RAKIT_SIMD_INLINE Floats reversed(Floats value) noexcept {
        const __m256 halves = _mm256_shuffle_ps(value.lanes, value.lanes, _MM_SHUFFLE(0, 1, 2, 3));
        return {_mm256_permute2f128_ps(halves, halves, 0x01)};
    }
    static RAKIT_SIMD_INLINE Floats load_even(const float* from) noexcept {
        return {
            _mm256_shuffle_ps(load_halves(from, from + float_lanes),
                              load_halves(from + half_lanes, from + float_lanes + half_lanes),
                              _MM_SHUFFLE(2, 0, 2, 0)),
        };
    }
    static RAKIT_SIMD_INLINE Floats load_odd(const float* from) noexcept {
        return {
            _mm256_shuffle_ps(load_halves(from, from + float_lanes),
                              load_halves(from + half_lanes, from + float_lanes + half_lanes),
                              _MM_SHUFFLE(3, 1, 3, 1)),
        };
    }
    static RAKIT_SIMD_INLINE void store_interleaved(float* out, Floats left,
                                                    Floats right) noexcept {
        const __m256 low = _mm256_unpacklo_ps(left.lanes, right.lanes);
        const __m256 high = _mm256_unpackhi_ps(left.lanes, right.lanes);
        _mm256_storeu_ps(out, _mm256_permute2f128_ps(low, high, low_halves));
        _mm256_storeu_ps(out + float_lanes, _mm256_permute2f128_ps(low, high, high_halves));
    }
    static RAKIT_SIMD_INLINE void store_interleaved(float* out, Floats first, Floats second,
                                                    Floats third, Floats fourth) noexcept {
        transpose_halves(first, second, third, fourth);
        _mm256_storeu_ps(out, _mm256_permute2f128_ps(first.lanes, second.lanes, low_halves));
        _mm256_storeu_ps(out + float_lanes,
                         _mm256_permute2f128_ps(third.lanes, fourth.lanes, low_halves));
        _mm256_storeu_ps(out + (std::size_t{2} * float_lanes),
                         _mm256_permute2f128_ps(first.lanes, second.lanes, high_halves));
        _mm256_storeu_ps(out + (std::size_t{3} * float_lanes),
                         _mm256_permute2f128_ps(third.lanes, fourth.lanes, high_halves));
    }
    static RAKIT_SIMD_INLINE void add_interleaved(float* out, Floats left, Floats right) noexcept {
        const __m256 low = _mm256_unpacklo_ps(left.lanes, right.lanes);
        const __m256 high = _mm256_unpackhi_ps(left.lanes, right.lanes);
        store(out, load(out) + Floats{_mm256_permute2f128_ps(low, high, low_halves)});
        store(out + float_lanes,
              load(out + float_lanes) + Floats{_mm256_permute2f128_ps(low, high, high_halves)});
    }

  private:
    static constexpr std::uint32_t half_lanes = 4;
    // For _mm256_permute2f128_ps: the low halves of both vectors, or the high
    // ones.
    static constexpr int low_halves = 0x20;
    static constexpr int high_halves = 0x31;

    // Transposes 4 by 4 floats in each half.
    static RAKIT_SIMD_INLINE void transpose_halves(Floats& first, Floats& second, Floats& third,
                                                   Floats& fourth) noexcept {
        const __m256 low_01 = _mm256_unpacklo_ps(first.lanes, second.lanes);
        const __m256 high_01 = _mm256_unpackhi_ps(first.lanes, second.lanes);
        const __m256 low_23 = _mm256_unpacklo_ps(third.lanes, fourth.lanes);
        const __m256 high_23 = _mm256_unpackhi_ps(third.lanes, fourth.lanes);
        first.lanes = _mm256_shuffle_ps(low_01, low_23, _MM_SHUFFLE(1, 0, 1, 0));
        second.lanes = _mm256_shuffle_ps(low_01, low_23, _MM_SHUFFLE(3, 2, 3, 2));
        third.lanes = _mm256_shuffle_ps(high_01, high_23, _MM_SHUFFLE(1, 0, 1, 0));
        fourth.lanes = _mm256_shuffle_ps(high_01, high_23, _MM_SHUFFLE(3, 2, 3, 2));
    }
    static RAKIT_SIMD_INLINE __m256 load_halves(const float* low, const float* high) noexcept {
        return _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_loadu_ps(low)), _mm_loadu_ps(high),
                                    1);
    }
};

} // namespace rakit::simd

// NOLINTEND(portability-simd-intrinsics)

RAKIT_SIMD_AVX2_END

#endif
