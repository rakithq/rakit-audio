// The versions of the mixer loops with SIMD instructions, for find_mix_loops().
// Each one has a source file of its own.
#pragma once

#include "rkau_build_options.h"

#include "core/mix_loops.hpp"
#include "simd/target.hpp"

namespace rakit::audio {

#if RKAU_SIMD && defined(RAKIT_SIMD_X64)
extern const MixLoops sse2_mix_loops;
// Only for a processor with has_avx2().
extern const MixLoops avx2_mix_loops;
#endif
#if RKAU_SIMD && defined(RAKIT_SIMD_ARM64)
extern const MixLoops neon_mix_loops;
#endif

} // namespace rakit::audio
