// The operations of the SIMD loops with SSE2: 4 floats or 2 doubles at once.
//
// Sse2, Avx2 (avx2.hpp) and Neon (neon.hpp) have the same operations, so a
// loop is a template over one of these types. No load or store needs an
// aligned address.
#pragma once

#include "simd/target.hpp"

#ifdef RAKIT_SIMD_X64

#include <cstddef>
#include <cstdint>
#include <emmintrin.h>

// NOLINTBEGIN(portability-simd-intrinsics): this layer is the one place for them.

namespace rakit::simd {

// A file with loops over Avx2 that also needs 4 lanes takes Sse2BesideAvx2: the
// same operations with other names. A compiler that does not put them inline
// makes AVX instructions from them there, and they must not get into the loops
// over Sse2.
template <bool BesideAvx2> struct Sse2Operations {
    static constexpr std::uint32_t float_lanes = 4;
    static constexpr std::uint32_t double_lanes = 2;

    struct Floats {
        __m128 lanes;
        friend RAKIT_SIMD_INLINE Floats operator+(Floats left, Floats right) noexcept {
            return {_mm_add_ps(left.lanes, right.lanes)};
        }
        friend RAKIT_SIMD_INLINE Floats operator-(Floats left, Floats right) noexcept {
            return {_mm_sub_ps(left.lanes, right.lanes)};
        }
        friend RAKIT_SIMD_INLINE Floats operator*(Floats left, Floats right) noexcept {
            return {_mm_mul_ps(left.lanes, right.lanes)};
        }
        friend RAKIT_SIMD_INLINE Floats operator-(Floats value) noexcept {
            return {_mm_xor_ps(value.lanes, _mm_set1_ps(-0.0F))};
        }
    };
    struct Doubles {
        __m128d lanes;
        friend RAKIT_SIMD_INLINE Doubles operator+(Doubles left, Doubles right) noexcept {
            return {_mm_add_pd(left.lanes, right.lanes)};
        }
        friend RAKIT_SIMD_INLINE Doubles operator*(Doubles left, Doubles right) noexcept {
            return {_mm_mul_pd(left.lanes, right.lanes)};
        }
    };
    // Whole numbers without a sign that wrap around.
    struct Integers {
        __m128i lanes;
        friend RAKIT_SIMD_INLINE Integers operator+(Integers left, Integers right) noexcept {
            return {_mm_add_epi32(left.lanes, right.lanes)};
        }
    };

    static RAKIT_SIMD_INLINE Floats splat(float value) noexcept { return {_mm_set1_ps(value)}; }
    static RAKIT_SIMD_INLINE Doubles splat(double value) noexcept { return {_mm_set1_pd(value)}; }
    static RAKIT_SIMD_INLINE Integers splat(std::uint32_t value) noexcept {
        return {_mm_set1_epi32(static_cast<int>(value))};
    }
    static RAKIT_SIMD_INLINE Floats load(const float* from) noexcept {
        return {_mm_loadu_ps(from)};
    }
    static RAKIT_SIMD_INLINE Doubles load(const double* from) noexcept {
        return {_mm_loadu_pd(from)};
    }
    static RAKIT_SIMD_INLINE Integers load(const std::uint32_t* from) noexcept {
        return {_mm_loadu_si128(reinterpret_cast<const __m128i*>(from))};
    }
    static RAKIT_SIMD_INLINE void store(float* out, Floats value) noexcept {
        _mm_storeu_ps(out, value.lanes);
    }
    static RAKIT_SIMD_INLINE void store(double* out, Doubles value) noexcept {
        _mm_storeu_pd(out, value.lanes);
    }

    // left * right + sum, with one rounding or with two.
    static RAKIT_SIMD_INLINE Floats multiply_add(Floats left, Floats right, Floats sum) noexcept {
        return (left * right) + sum;
    }
    // value - left * right, with one rounding or with two.
    static RAKIT_SIMD_INLINE Floats subtract_product(Floats value, Floats left,
                                                     Floats right) noexcept {
        return value - (left * right);
    }
    static RAKIT_SIMD_INLINE Doubles multiply_add(Doubles left, Doubles right,
                                                  Doubles sum) noexcept {
        return (left * right) + sum;
    }
    // The sum of all lanes.
    static RAKIT_SIMD_INLINE double sum(Doubles value) noexcept {
        return _mm_cvtsd_f64(_mm_add_sd(value.lanes, _mm_unpackhi_pd(value.lanes, value.lanes)));
    }
    // Loads double_lanes floats as doubles.
    static RAKIT_SIMD_INLINE Doubles load_widened(const float* from) noexcept {
        return {_mm_cvtps_pd(_mm_castpd_ps(_mm_load_sd(reinterpret_cast<const double*>(from))))};
    }
    // Stores double_lanes doubles as floats.
    static RAKIT_SIMD_INLINE void store_narrowed(float* out, Doubles value) noexcept {
        _mm_store_sd(reinterpret_cast<double*>(out), _mm_castps_pd(_mm_cvtpd_ps(value.lanes)));
    }
    // Each lane divided by 2^32, with one rounding.
    static RAKIT_SIMD_INLINE Floats fraction(Integers value) noexcept {
        // SSE2 has only a conversion of signed numbers. Each half is exact, so
        // only the sum rounds.
        constexpr int half_bits = 16;
        constexpr float high_scale = 1.0F / 65536.0F;
        constexpr float low_scale = 1.0F / 4294967296.0F;
        const Floats low = {_mm_cvtepi32_ps(_mm_and_si128(value.lanes, _mm_set1_epi32(0xFFFF)))};
        const Floats high = {_mm_cvtepi32_ps(_mm_srli_epi32(value.lanes, half_bits))};
        return (high * splat(high_scale)) + (low * splat(low_scale));
    }
    // Loads 4 floats from each of float_lanes addresses: `first` gets the first
    // one of each address, `second` the second one, and so on.
    static RAKIT_SIMD_INLINE void load_columns(const float* const* from, Floats& first,
                                               Floats& second, Floats& third,
                                               Floats& fourth) noexcept {
        first = load(from[0]);
        second = load(from[1]);
        third = load(from[2]);
        fourth = load(from[3]);
        _MM_TRANSPOSE4_PS(first.lanes, second.lanes, third.lanes, fourth.lanes);
    }
    // The lanes in the other order.
    static RAKIT_SIMD_INLINE Floats reversed(Floats value) noexcept {
        return {_mm_shuffle_ps(value.lanes, value.lanes, _MM_SHUFFLE(0, 1, 2, 3))};
    }
    // The floats 0, 2, 4 and so on of the 2 * float_lanes floats at `from`.
    static RAKIT_SIMD_INLINE Floats load_even(const float* from) noexcept {
        return {
            _mm_shuffle_ps(_mm_loadu_ps(from), _mm_loadu_ps(from + float_lanes),
                           _MM_SHUFFLE(2, 0, 2, 0)),
        };
    }
    // The floats 1, 3, 5 and so on of them.
    static RAKIT_SIMD_INLINE Floats load_odd(const float* from) noexcept {
        return {
            _mm_shuffle_ps(_mm_loadu_ps(from), _mm_loadu_ps(from + float_lanes),
                           _MM_SHUFFLE(3, 1, 3, 1)),
        };
    }
    // Stores the first lane of `left`, the first one of `right`, the second one
    // of `left` and so on.
    static RAKIT_SIMD_INLINE void store_interleaved(float* out, Floats left,
                                                    Floats right) noexcept {
        _mm_storeu_ps(out, _mm_unpacklo_ps(left.lanes, right.lanes));
        _mm_storeu_ps(out + float_lanes, _mm_unpackhi_ps(left.lanes, right.lanes));
    }
    // The same for four.
    static RAKIT_SIMD_INLINE void store_interleaved(float* out, Floats first, Floats second,
                                                    Floats third, Floats fourth) noexcept {
        _MM_TRANSPOSE4_PS(first.lanes, second.lanes, third.lanes, fourth.lanes);
        store(out, first);
        store(out + float_lanes, second);
        store(out + (std::size_t{2} * float_lanes), third);
        store(out + (std::size_t{3} * float_lanes), fourth);
    }
    // Adds the first lane of `left`, the first one of `right`, the second one of
    // `left` and so on to the 2 * float_lanes floats at `out`.
    static RAKIT_SIMD_INLINE void add_interleaved(float* out, Floats left, Floats right) noexcept {
        store(out, load(out) + Floats{_mm_unpacklo_ps(left.lanes, right.lanes)});
        store(out + float_lanes,
              load(out + float_lanes) + Floats{_mm_unpackhi_ps(left.lanes, right.lanes)});
    }
};

using Sse2 = Sse2Operations<false>;
using Sse2BesideAvx2 = Sse2Operations<true>;

} // namespace rakit::simd

// NOLINTEND(portability-simd-intrinsics)

#endif
