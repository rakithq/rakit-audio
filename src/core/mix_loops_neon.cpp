// NOLINTBEGIN(misc-include-cleaner): the check runs on x64 only.
#include "rkau_build_options.h"

#include "core/mix_loops_versions.hpp"
#include "simd/target.hpp"
// NOLINTEND(misc-include-cleaner)

#if RKAU_SIMD && defined(RAKIT_SIMD_ARM64)

#include "core/mix_loops.hpp"
#include "core/mix_loops_simd.hpp"
#include "simd/cpu.hpp"
#include "simd/neon.hpp"

namespace rakit::audio {

constinit const MixLoops neon_mix_loops = simd_mix_loops<simd::Neon>(simd::InstructionSet::neon);

} // namespace rakit::audio

#endif
