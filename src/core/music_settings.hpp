// The limits of a piece of music and the length of its sections
// (docs/adr/0027-interactive-music.md).
#pragma once

#include "core/loop_points.hpp"

#include <cstdint>

namespace rakit::audio {

constexpr std::uint32_t max_music_sections = 32;
constexpr std::uint32_t max_section_layers = 8;
constexpr double min_bpm = 20.0;
constexpr double max_bpm = 400.0;
constexpr std::uint32_t default_beats_per_bar = 4;
constexpr std::uint32_t max_beats_per_bar = 16;
constexpr std::uint32_t max_section_bars = 1024;
// A stream needs this time for a pass.
constexpr double min_section_seconds = min_stream_loop_seconds;

// The time that `bars` bars take.
[[nodiscard]] constexpr double seconds_of_bars(std::uint32_t bars, std::uint32_t beats_per_bar,
                                               double bpm) noexcept {
    constexpr double seconds_per_minute = 60.0;
    return static_cast<double>(bars) * static_cast<double>(beats_per_bar) * seconds_per_minute /
           bpm;
}

} // namespace rakit::audio
