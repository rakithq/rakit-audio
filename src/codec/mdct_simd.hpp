// The inverse MDCT, written once over the operations of one set of SIMD
// instructions (src/simd/). Only the source files of the SIMD versions include
// it. As core/mix_loops_simd.hpp, it uses no inline function of another header.
//
// An inverse MDCT of N samples is a complex FFT of N / 4 values between two
// rotations of these values. The FFT is the one of Stockham: each stage reads
// one array and writes another one, with the values in the order that the next
// stage needs, so there is no step that sorts them. A stage makes FFTs of 4
// values each, and an N / 4 that is no power of 4 ends with one stage of 2.
// The real and the imaginary parts are in arrays of their own, so a vector has
// only parts of one kind.
#pragma once

#include "codec/mdct_versions.hpp"
#include "codec/vorbis_stb.h"
#include "simd/target.hpp"

#include <cstddef>

namespace rakit::audio::codec {

// `Few` has the operations for 4 floats: the smallest arrays do not fill a
// larger vector.
template <class Simd, class Few> class SimdMdct {
  public:
    // The transform of RakitAudioVorbisMdct.
    // NOLINTBEGIN(readability-non-const-parameter): it writes to `work`.
    static void transform(const float* rotations, const float* turns, float* samples, int size,
                          float* work) noexcept {
        // NOLINTEND(readability-non-const-parameter)
        const int half = size / 2;
        const int quarter = size / 4;
        // The input is in the first half of `samples`, so the second half is
        // free until the end.
        Parts from = {.real = work, .imaginary = work + quarter};
        Parts target = {.real = samples + half, .imaginary = samples + half + quarter};
        rotate_input(rotations, samples, from, quarter);
        int length = quarter;
        int stride = 1;
        for (; length >= 4; length /= 4, stride *= 4) {
            const int part = length / 4;
            if (stride == 1) {
                if (part >= lanes<Simd>) {
                    first_stage<Simd>(turns, from, target, part);
                } else {
                    first_stage<Few>(turns, from, target, part);
                }
            } else if (stride >= lanes<Simd>) {
                later_stage<Simd>(turns, from, target, part, stride);
            } else {
                later_stage<Few>(turns, from, target, part, stride);
            }
            turns += turns_of_part * part;
            const Parts done = target;
            target = from;
            from = done;
        }
        if (length == 2) {
            last_stage_of_2(from, target, stride);
            from = target;
        }
        const Parts result = {.real = work, .imaginary = work + quarter};
        rotate_result(rotations, from, result, quarter);
        write_samples(result, samples, quarter);
    }

  private:
    // The three turns of an FFT of 4, each one with a real and an imaginary part.
    static constexpr std::ptrdiff_t turns_of_part = 6;

    struct Parts {
        float* real;
        float* imaginary;
    };
    template <class Vector> struct Value {
        Vector::Floats real;
        Vector::Floats imaginary;
    };
    using Floats = Simd::Floats;

    template <class Vector> static constexpr int lanes = static_cast<int>(Vector::float_lanes);

    template <class Vector>
    static RAKIT_SIMD_INLINE Value<Vector> load(const Parts& from, std::ptrdiff_t index) noexcept {
        return {Vector::load(from.real + index), Vector::load(from.imaginary + index)};
    }
    template <class Vector>
    static RAKIT_SIMD_INLINE void store(const Parts& target, std::ptrdiff_t index,
                                        Value<Vector> value) noexcept {
        Vector::store(target.real + index, value.real);
        Vector::store(target.imaginary + index, value.imaginary);
    }
    template <class Vector>
    static RAKIT_SIMD_INLINE Value<Vector> add(Value<Vector> left, Value<Vector> right) noexcept {
        return {left.real + right.real, left.imaginary + right.imaginary};
    }
    template <class Vector>
    static RAKIT_SIMD_INLINE Value<Vector> subtract(Value<Vector> left,
                                                    Value<Vector> right) noexcept {
        return {left.real - right.real, left.imaginary - right.imaginary};
    }
    template <class Vector>
    static RAKIT_SIMD_INLINE Value<Vector> multiply(Value<Vector> left,
                                                    Value<Vector> right) noexcept {
        return {
            Vector::subtract_product(left.real * right.real, left.imaginary, right.imaginary),
            Vector::multiply_add(left.imaginary, right.real, left.real * right.imaginary),
        };
    }

    // The four results of an FFT of 4 values.
    template <class Vector> struct Four {
        Value<Vector> first;
        Value<Vector> second;
        Value<Vector> third;
        Value<Vector> fourth;
    };
    // The FFT of the values at `index` and 1, 2 and 3 times `apart` after it.
    template <class Vector>
    static RAKIT_SIMD_INLINE Four<Vector> fft_of_4(const Parts& from, std::ptrdiff_t index,
                                                   std::ptrdiff_t apart) noexcept {
        const Value<Vector> first = load<Vector>(from, index);
        const Value<Vector> second = load<Vector>(from, index + apart);
        const Value<Vector> third = load<Vector>(from, index + (2 * apart));
        const Value<Vector> fourth = load<Vector>(from, index + (3 * apart));
        const Value<Vector> even_sum = add<Vector>(first, third);
        const Value<Vector> even_rest = subtract<Vector>(first, third);
        const Value<Vector> odd_sum = add<Vector>(second, fourth);
        const Value<Vector> odd_rest = subtract<Vector>(second, fourth);
        // odd_rest times -i.
        const Value<Vector> turned = {odd_rest.imaginary, -odd_rest.real};
        return {
            .first = add<Vector>(even_sum, odd_sum),
            .second = add<Vector>(even_rest, turned),
            .third = subtract<Vector>(even_sum, odd_sum),
            .fourth = subtract<Vector>(even_rest, turned),
        };
    }

    // The turn of the value `power` of an FFT of 4: one for each lane, from the
    // FFT `index` on.
    template <class Vector>
    static RAKIT_SIMD_INLINE Value<Vector> turns_at(const float* turns, int part, int power,
                                                    int index) noexcept {
        const float* values = turns + (std::ptrdiff_t{2} * part * (power - 1)) + index;
        return {Vector::load(values), Vector::load(values + part)};
    }
    // The same one for all lanes.
    template <class Vector>
    static RAKIT_SIMD_INLINE Value<Vector> turn_at(const float* turns, int part, int power,
                                                   int index) noexcept {
        const float* values = turns + (std::ptrdiff_t{2} * part * (power - 1)) + index;
        return {Vector::splat(values[0]), Vector::splat(values[part])};
    }

    // The first stage: `part` FFTs, each one with turns of its own.
    template <class Vector>
    static void first_stage(const float* turns, const Parts& from, const Parts& target,
                            int part) noexcept {
        for (int index = 0; index < part; index += lanes<Vector>) {
            const Four<Vector> four = fft_of_4<Vector>(from, index, part);
            const Value<Vector> second =
                multiply<Vector>(four.second, turns_at<Vector>(turns, part, 1, index));
            const Value<Vector> third =
                multiply<Vector>(four.third, turns_at<Vector>(turns, part, 2, index));
            const Value<Vector> fourth =
                multiply<Vector>(four.fourth, turns_at<Vector>(turns, part, 3, index));
            const std::ptrdiff_t out = std::ptrdiff_t{4} * index;
            Vector::store_interleaved(target.real + out, four.first.real, second.real, third.real,
                                      fourth.real);
            Vector::store_interleaved(target.imaginary + out, four.first.imaginary,
                                      second.imaginary, third.imaginary, fourth.imaginary);
        }
    }

    // A later stage: `part` groups of `stride` FFTs, and each group has one
    // turn. The first group turns by nothing.
    template <class Vector>
    static void later_stage(const float* turns, const Parts& from, const Parts& target, int part,
                            int stride) noexcept {
        const std::ptrdiff_t apart = std::ptrdiff_t{stride} * part;
        for (int lane = 0; lane < stride; lane += lanes<Vector>) {
            store_four<Vector>(target, lane, stride, fft_of_4<Vector>(from, lane, apart));
        }
        for (int index = 1; index < part; ++index) {
            const Value<Vector> second = turn_at<Vector>(turns, part, 1, index);
            const Value<Vector> third = turn_at<Vector>(turns, part, 2, index);
            const Value<Vector> fourth = turn_at<Vector>(turns, part, 3, index);
            const std::ptrdiff_t group = std::ptrdiff_t{stride} * index;
            for (int lane = 0; lane < stride; lane += lanes<Vector>) {
                Four<Vector> four = fft_of_4<Vector>(from, group + lane, apart);
                four.second = multiply<Vector>(four.second, second);
                four.third = multiply<Vector>(four.third, third);
                four.fourth = multiply<Vector>(four.fourth, fourth);
                store_four<Vector>(target, (4 * group) + lane, stride, four);
            }
        }
    }
    template <class Vector>
    static RAKIT_SIMD_INLINE void store_four(const Parts& target, std::ptrdiff_t index, int stride,
                                             const Four<Vector>& four) noexcept {
        store<Vector>(target, index, four.first);
        store<Vector>(target, index + stride, four.second);
        store<Vector>(target, index + (std::ptrdiff_t{2} * stride), four.third);
        store<Vector>(target, index + (std::ptrdiff_t{3} * stride), four.fourth);
    }

    // `stride` FFTs of 2 values, 16 or more.
    static void last_stage_of_2(const Parts& from, const Parts& target, int stride) noexcept {
        for (int lane = 0; lane < stride; lane += lanes<Simd>) {
            const Value<Simd> first = load<Simd>(from, lane);
            const Value<Simd> second = load<Simd>(from, lane + stride);
            store<Simd>(target, lane, add<Simd>(first, second));
            store<Simd>(target, lane + stride, subtract<Simd>(first, second));
        }
    }

    // Makes the input of the FFT: the even values from the start of `samples`
    // and the odd ones from the end of their first half.
    static void rotate_input(const float* rotations, const float* samples, const Parts& target,
                             int quarter) noexcept {
        for (int index = 0; index < quarter; index += lanes<Simd>) {
            const std::ptrdiff_t place = std::ptrdiff_t{2} * index;
            const Floats even = Simd::load_even(samples + place);
            const Floats odd = Simd::reversed(
                Simd::load_odd(samples + ((std::ptrdiff_t{2} * (quarter - lanes<Simd>)) - place)));
            const Floats cosine = Simd::load(rotations + index);
            const Floats sine = Simd::load(rotations + quarter + index);
            Simd::store(target.real + index, Simd::subtract_product(odd * cosine, even, sine));
            Simd::store(target.imaginary + index, -Simd::multiply_add(even, cosine, odd * sine));
        }
    }

    // Rotates the output of the FFT back.
    static void rotate_result(const float* rotations, const Parts& from, const Parts& target,
                              int quarter) noexcept {
        for (int index = 0; index < quarter; index += lanes<Simd>) {
            const Value<Simd> value = load<Simd>(from, index);
            const Floats cosine = Simd::load(rotations + index);
            const Floats sine = Simd::load(rotations + quarter + index);
            Simd::store(target.real + index,
                        Simd::multiply_add(value.imaginary, sine, value.real * cosine));
            Simd::store(target.imaginary + index,
                        Simd::subtract_product(value.imaginary * cosine, value.real, sine));
        }
    }

    // Writes the middle half of the samples. The other two quarters are its
    // mirrors.
    static void write_samples(const Parts& from, float* samples, int quarter) noexcept {
        float* const middle = samples + quarter;
        for (int index = 0; index < quarter; index += lanes<Simd>) {
            Simd::store_interleaved(
                middle + (std::ptrdiff_t{2} * index), Simd::load(from.real + index),
                Simd::reversed(Simd::load(from.imaginary + quarter - lanes<Simd> - index)));
        }
        float* const last = middle + (std::ptrdiff_t{2} * quarter);
        for (int index = 0; index < quarter; index += lanes<Simd>) {
            Simd::store(samples + index,
                        -Simd::reversed(Simd::load(middle + quarter - lanes<Simd> - index)));
            Simd::store(last + index, Simd::reversed(Simd::load(last - lanes<Simd> - index)));
        }
    }
};

// The transform over the operations `Simd`, and `Few` for 4 floats.
template <class Simd, class Few> constexpr RakitAudioVorbisMdct simd_mdct() noexcept {
    return RakitAudioVorbisMdct{
        .make_tables = &make_mdct_tables,
        .transform = &SimdMdct<Simd, Few>::transform,
    };
}

} // namespace rakit::audio::codec
