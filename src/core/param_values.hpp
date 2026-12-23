// How the values of game parameters move and change
// (docs/adr/0012-game-parameters-curves-and-sound-sets.md).
#pragma once

#include "core/parameters.hpp"

#include <algorithm>
#include <cmath>
#include <span>

namespace rakit::audio {

// How far the value of `param` moves in one second: the full range over the
// smoothing time, or 0 (the value jumps) for no smoothing and for a speed
// that a double cannot hold.
inline double smoothing_speed(const EventParam& param) noexcept {
    if (param.smoothing_seconds <= 0.0) {
        return 0.0;
    }
    const double speed = (param.max - param.min) / param.smoothing_seconds;
    return std::isfinite(speed) ? speed : 0.0;
}

// The state of `param` after a reload of its event file. `old` are the states
// before it. The value that the game set stays, inside the new
// range. A value that it did not set moves to the new default.
inline ParamState reloaded_param(const EventParam& param, std::span<const ParamState> old,
                                 bool started) noexcept {
    ParamState state{
        .name_index = param.name_index,
        .kind = param.kind,
        .set = false,
        .value = param.default_value,
        .target = param.default_value,
        .speed = smoothing_speed(param),
    };
    const auto found = std::ranges::find(old, param.name_index, &ParamState::name_index);
    if (param.kind == ParamKind::number && found != old.end() && found->kind == param.kind) {
        state.set = found->set;
        if (found->set) {
            state.target = std::clamp(found->target, param.min, param.max);
        }
        // Before the start, a change applies at once.
        state.value = started ? found->value : state.target;
    }
    return state;
}

// Moves the values of `params` to their targets over `seconds`. Gives true when
// a value changed.
inline bool step_values(InstanceParams& params, double seconds) noexcept {
    bool moved = false;
    for (ParamState& state : std::span(params.values).first(params.count)) {
        if (state.value == state.target) {
            continue;
        }
        moved = true;
        const double step = state.speed * seconds;
        if (state.speed == 0.0 || std::abs(state.target - state.value) <= step) {
            state.value = state.target;
        } else {
            state.value += state.target > state.value ? step : -step;
        }
    }
    return moved;
}

} // namespace rakit::audio
