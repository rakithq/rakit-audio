// The moves of the ducking rules and the snapshots on the game thread: a
// level from 0 (no effect) to 1 (the full effect) that each update moves.
#pragma once

#include <cmath>

namespace rakit::audio {

// The most game time that one update moves a level. The output needs the same
// time for its ramp, so after a frame that took long, the next update would
// find the output far behind the level, and the value would jump to it.
constexpr double longest_step_seconds = 0.1;

// Moves `level` towards 1 when `rises` is true, else towards 0, over `seconds`
// of time. The whole way takes `whole_seconds`. Gives the time that it moved,
// which is shorter when it reaches its end.
inline double step_level(double& level, bool rises, double whole_seconds, double seconds) noexcept {
    const double goal = rises ? 1.0 : 0.0;
    const double needed_seconds = std::abs(goal - level) * whole_seconds;
    if (needed_seconds <= seconds) {
        level = goal;
        return needed_seconds;
    }
    level += std::copysign(seconds / whole_seconds, goal - level);
    return seconds;
}

} // namespace rakit::audio
