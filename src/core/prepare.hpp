#pragma once

#include <cstdint>

namespace rakit::audio {

// Why a source is not ready to start.
enum class Prepare : std::uint8_t {
    // A stream waits for a read of the host.
    wait,
    // The sound cannot play.
    failed,
    // The play starts after the end of its sound.
    ended,
};

} // namespace rakit::audio
