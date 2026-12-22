#include "rkau_build_options.h"

#include "core/mix_loops_versions.hpp"
#include "simd/target.hpp"

#if RKAU_SIMD && defined(RAKIT_SIMD_X64)

// All other headers first: only the loops themselves can have AVX2
// instructions.
#include "core/mix_loops.hpp"
#include "simd/avx2.hpp"
#include "simd/cpu.hpp"

// NOLINTBEGIN(misc-include-cleaner): mix_loops_simd.hpp uses them.
#include <cstddef>
#include <cstdint>
// NOLINTEND(misc-include-cleaner)

RAKIT_SIMD_AVX2_BEGIN

#include "core/mix_loops_simd.hpp"

namespace rakit::audio {

constinit const MixLoops avx2_mix_loops = simd_mix_loops<simd::Avx2>(simd::InstructionSet::avx2);

} // namespace rakit::audio

RAKIT_SIMD_AVX2_END

#endif
