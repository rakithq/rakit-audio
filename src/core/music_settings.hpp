// The limits of a piece of music and the length of its sections
// (docs/adr/0027-interactive-music.md).
#pragma once

#include "core/loop_points.hpp"

#include <cmath>
#include <cstdint>
#include <string_view>

namespace rakit::audio {

constexpr std::uint32_t max_music_sections = 32;
constexpr std::uint32_t max_section_layers = 8;
// In place of the index of a layer in its section: no layer.
constexpr std::uint32_t no_layer = 0xFFFFFFFFU;
constexpr double min_bpm = 20.0;
constexpr double max_bpm = 400.0;
constexpr std::uint32_t default_beats_per_bar = 4;
constexpr std::uint32_t max_beats_per_bar = 16;
constexpr std::uint32_t max_section_bars = 1024;
// A stream needs this time for a pass.
constexpr double min_section_seconds = min_stream_loop_seconds;
// The fade out of a section that the music leaves before its end.
constexpr double default_section_fade_seconds = 0.4;

// When the music can go to a section: at the next bar, the next beat or the end
// of the section that plays, or at once.
enum class ChangeAt : std::uint8_t { bar, beat, end, now };

// When the sound of an event can start: at once, or at the next line of a grid
// on the music (docs/adr/0027-interactive-music.md).
enum class StartAt : std::uint8_t { now, bar, beat, half_beat, quarter_beat };

// The end of the warning "<the sound> has " for a layer that cannot stay with
// the others.
constexpr std::string_view other_layer_rate_text =
    "another sample rate than the first layer of its section; the section plays without it";

// The time that `bars` bars take.
[[nodiscard]] constexpr double seconds_of_bars(std::uint32_t bars, std::uint32_t beats_per_bar,
                                               double bpm) noexcept {
    constexpr double seconds_per_minute = 60.0;
    return static_cast<double>(bars) * static_cast<double>(beats_per_bar) * seconds_per_minute /
           bpm;
}

// The frames of a section of `seconds` in its sound files: the whole ones. A
// length that is a whole number of frames can come out a little too small, so
// a small part of a frame counts as one more.
[[nodiscard]] inline std::uint64_t section_frames(double seconds,
                                                  std::uint32_t sample_rate) noexcept {
    constexpr double rounding = 1e-6;
    return static_cast<std::uint64_t>(
        std::floor((seconds * static_cast<double>(sample_rate)) + rounding));
}

} // namespace rakit::audio
