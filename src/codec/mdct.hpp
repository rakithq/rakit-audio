// The inverse MDCT (modified discrete cosine transform) of the Vorbis decoder
// with SIMD instructions. stb_vorbis has a plain one, which runs where no
// version with SIMD instructions can (docs/adr/0026-own-simd-layer.md).
#pragma once

#include "codec/vorbis_stb.h"
#include "simd/cpu.hpp"

namespace rakit::audio::codec {

// The transform with `instructions`, or null when this build or this processor
// does not have it. There is no plain version: the plain one is a part of
// stb_vorbis.
[[nodiscard]] const RakitAudioVorbisMdct* find_mdct(simd::InstructionSet instructions) noexcept;

// The fastest transform that this build and this processor have, or null.
[[nodiscard]] const RakitAudioVorbisMdct* best_mdct() noexcept;

} // namespace rakit::audio::codec
