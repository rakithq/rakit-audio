#include "rkau_build_options.h"

#include "codec/mdct_versions.hpp"
#include "simd/target.hpp"

#if RKAU_SIMD && RKAU_VORBIS && defined(RAKIT_SIMD_X64)

#include "codec/mdct_simd.hpp"
#include "codec/vorbis_stb.h"
#include "simd/sse2.hpp"

namespace rakit::audio::codec {

constinit const RakitAudioVorbisMdct sse2_mdct = simd_mdct<simd::Sse2, simd::Sse2>();

} // namespace rakit::audio::codec

#endif
