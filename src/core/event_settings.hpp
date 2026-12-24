// The settings of a sound event that an event file gives: how the event
// picks its variants, its random ranges, its fades, its priority and its
// instance limit.
#pragma once

#include "core/loop_points.hpp"
#include "core/music_settings.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

namespace rakit::audio {

// The frames of `seconds` at `sample_rate`, rounded to the nearest one, at most
// the largest count.
[[nodiscard]] inline std::uint32_t frames_of_seconds(double seconds,
                                                     std::uint32_t sample_rate) noexcept {
    constexpr double max_frames = std::numeric_limits<std::uint32_t>::max();
    return static_cast<std::uint32_t>(std::min(std::round(seconds * sample_rate), max_frames));
}

// How an event picks the variant of each new instance.
enum class PickMode : std::uint8_t {
    // Any variant, each with the same chance.
    random,
    // Any variant other than the last one, each with the same chance.
    random_no_repeat,
    // The variants in file order, then again from the first.
    sequence,
};

// What a play does when the event has max_instances playing instances.
enum class LimitBehavior : std::uint8_t {
    // The new instance does not start.
    skip,
    // The oldest playing instance stops with the fade out of the event.
    stop_oldest,
    // The quietest playing instance stops with the fade out of the event.
    stop_quietest,
};

// A value from `min` to `max`. When they are equal, the value is fixed.
struct ValueRange {
    double min = 0.0;
    double max = 0.0;
};

constexpr double min_volume_db = -96.0;
constexpr double max_volume_db = 24.0;
constexpr double min_pitch_semitones = -24.0;
constexpr double max_pitch_semitones = 24.0;
constexpr std::uint32_t default_priority = 128;
constexpr std::uint32_t max_priority = 255;
// The largest max_instances of an event: the largest pool.
constexpr std::uint32_t max_event_instances = 65536;
// The largest loop point of an event: more than 24 hours at 48 kHz.
constexpr std::uint32_t max_loop_frame = 0xFFFFFFFFU;

// How a sound leaves its loop when the game ends it
// (docs/adr/0025-loop-ending.md).
enum class LoopExit : std::uint8_t {
    // The pass that plays goes on to its end, and the ending follows it.
    pass_end,
    // The sound crosses over to its ending at once.
    now,
};

// The longest crossfade of LoopExit::now.
constexpr double max_loop_exit_fade_seconds = 1.0;
constexpr double default_loop_exit_fade_seconds = 0.01;

struct EventSettings {
    PickMode pick = PickMode::random;
    // A random value from the range for each new instance.
    ValueRange volume_db;
    ValueRange pitch_semitones;
    // A sound with a line of the music here waits for it.
    StartAt start_at = StartAt::now;
    double fade_in_seconds = 0.0;
    double fade_out_seconds = 0.0;
    // The picked variant plays again with no gap, until the instance stops:
    // from its start, or the part between its loop points.
    bool loop = false;
    // The loop points for all variants, in place of those of the sound files.
    std::optional<LoopPoints> loop_points;
    LoopExit loop_exit = LoopExit::pass_end;
    double loop_exit_fade_seconds = default_loop_exit_fade_seconds;
    // From 0 to 255. Higher wins when all voices play.
    std::uint8_t priority = default_priority;
    // The most playing instances of the event, or 0 for no limit.
    std::uint32_t max_instances = 0;
    LimitBehavior at_limit = LimitBehavior::skip;
};

} // namespace rakit::audio
