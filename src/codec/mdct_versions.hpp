// The versions of the inverse MDCT with SIMD instructions, for find_mdct().
// Each one has a source file of its own.
#pragma once

#include "rkau_build_options.h"

#include "codec/vorbis_stb.h"
#include "simd/target.hpp"

namespace rakit::audio::codec {

#if RKAU_SIMD && RKAU_VORBIS && defined(RAKIT_SIMD_X64)
extern const RakitAudioVorbisMdct sse2_mdct;
// Only for a processor with has_avx2().
extern const RakitAudioVorbisMdct avx2_mdct;
#endif
#if RKAU_SIMD && RKAU_VORBIS && defined(RAKIT_SIMD_ARM64)
extern const RakitAudioVorbisMdct neon_mdct;
#endif

// Writes the tables of RakitAudioVorbisMdct. All versions use the same ones.
void make_mdct_tables(int size, float* rotations, float* turns) noexcept;

} // namespace rakit::audio::codec
