#include "rkau_build_options.h"

#include "core/mix_loops_versions.hpp"
#include "simd/target.hpp"

#if RKAU_SIMD && defined(RAKIT_SIMD_X64)

#include "core/mix_loops.hpp"
#include "core/mix_loops_simd.hpp"
#include "simd/cpu.hpp"
#include "simd/sse2.hpp"

namespace rakit::audio {

constinit const MixLoops sse2_mix_loops = simd_mix_loops<simd::Sse2>(simd::InstructionSet::sse2);

} // namespace rakit::audio

#endif
