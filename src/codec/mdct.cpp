#include "rkau_build_options.h"

#include "codec/mdct.hpp"

#include "codec/mdct_versions.hpp"
#include "codec/vorbis_stb.h"
#include "simd/cpu.hpp"
#include "simd/target.hpp"

#include <cmath>
#include <cstddef>

namespace rakit::audio::codec {

void make_mdct_tables(int size, float* rotations, float* turns) noexcept {
    const double circle = 2.0 * std::acos(-1.0);
    const int quarter = size / 4;
    for (int index = 0; index < quarter; ++index) {
        const double angle = circle * (index + 0.125) / size;
        rotations[index] = static_cast<float>(std::cos(angle));
        rotations[quarter + index] = static_cast<float>(std::sin(angle));
    }
    for (int length = quarter; length >= 4; length /= 4) {
        const int part = length / 4;
        for (int power = 1; power <= 3; ++power) {
            for (int index = 0; index < part; ++index) {
                const double angle = -circle * index * power / length;
                turns[index] = static_cast<float>(std::cos(angle));
                turns[part + index] = static_cast<float>(std::sin(angle));
            }
            turns += std::ptrdiff_t{2} * part;
        }
    }
}

const RakitAudioVorbisMdct* find_mdct(simd::InstructionSet instructions) noexcept {
#if RKAU_SIMD && RKAU_VORBIS && defined(RAKIT_SIMD_X64)
    if (instructions == simd::InstructionSet::sse2) {
        return &sse2_mdct;
    }
    if (instructions == simd::InstructionSet::avx2 && simd::has_avx2()) {
        return &avx2_mdct;
    }
#elif RKAU_SIMD && RKAU_VORBIS && defined(RAKIT_SIMD_ARM64)
    if (instructions == simd::InstructionSet::neon) {
        return &neon_mdct;
    }
#else
    static_cast<void>(instructions);
#endif
    return nullptr;
}

const RakitAudioVorbisMdct* best_mdct() noexcept {
    for (const simd::InstructionSet instructions : simd::vector_instructions) {
        if (const RakitAudioVorbisMdct* mdct = find_mdct(instructions)) {
            return mdct;
        }
    }
    return nullptr;
}

} // namespace rakit::audio::codec
