#include "rkau_build_options.h"

#include "codec/mdct_versions.hpp"
#include "simd/target.hpp"

#if RKAU_SIMD && RKAU_VORBIS && defined(RAKIT_SIMD_X64)

// All other headers first: only the loops themselves can have AVX2
// instructions.
#include "codec/vorbis_stb.h"
#include "simd/avx2.hpp"
#include "simd/sse2.hpp"

// NOLINTBEGIN(misc-include-cleaner): mdct_simd.hpp uses it.
#include <cstddef>
// NOLINTEND(misc-include-cleaner)

RAKIT_SIMD_AVX2_BEGIN

#include "codec/mdct_simd.hpp"

namespace rakit::audio::codec {

constinit const RakitAudioVorbisMdct avx2_mdct = simd_mdct<simd::Avx2, simd::Sse2BesideAvx2>();

} // namespace rakit::audio::codec

RAKIT_SIMD_AVX2_END

#endif
