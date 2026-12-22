// NOLINTBEGIN(misc-include-cleaner): the check runs on x64 only.
#include "rkau_build_options.h"

#include "codec/mdct_versions.hpp"
#include "simd/target.hpp"
// NOLINTEND(misc-include-cleaner)

#if RKAU_SIMD && RKAU_VORBIS && defined(RAKIT_SIMD_ARM64)

#include "codec/mdct_simd.hpp"
#include "codec/vorbis_stb.h"
#include "simd/neon.hpp"

namespace rakit::audio::codec {

constinit const RakitAudioVorbisMdct neon_mdct = simd_mdct<simd::Neon, simd::Neon>();

} // namespace rakit::audio::codec

#endif
