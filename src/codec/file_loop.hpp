// The loop points that music tools write into sound files: the "smpl" chunk
// of a WAV file, and the comments LOOPSTART, LOOPLENGTH and LOOPEND of an Ogg
// Vorbis file (docs/adr/0024-start-position-and-loop-points.md).
#pragma once

#include "core/loop_points.hpp"

#include <string_view>

namespace rakit::audio::codec {

// The first forward loop in `body`, the bytes of a "smpl" chunk, or the whole
// sound. A loop with no frames gives points that resolve_loop() finds.
[[nodiscard]] LoopPoints read_smpl_loop(std::string_view body) noexcept;

// The loop points in the comments of the Ogg Vorbis file with the start
// `bytes`, or the whole sound. Values that are not frame numbers do not count.
[[nodiscard]] LoopPoints read_vorbis_loop(std::string_view bytes) noexcept;

// The loop points of a WAV file or an Ogg Vorbis file, `bytes`.
[[nodiscard]] LoopPoints read_file_loop(std::string_view bytes) noexcept;

} // namespace rakit::audio::codec
