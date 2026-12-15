// The curves of an event: the voice values that the game parameter values
// of an instance give (docs/adr/0012-game-parameters-curves-and-sound-sets.md).
#pragma once

#include "core/parameters.hpp"

#include <algorithm>
#include <cmath>
#include <span>

namespace rakit::audio {

// The value of the curve `points` (x going up, at least one point) at the
// parameter value `param_value`:
// a straight line between two points, in octaves for a cutoff, and the
// value of the first or the last point outside them.
inline double curve_value(std::span<const CurvePoint> points, CurveTarget target,
                          double param_value) noexcept {
    if (param_value <= points.front().x) {
        return points.front().y;
    }
    if (param_value >= points.back().x) {
        return points.back().y;
    }
    const auto after = std::ranges::upper_bound(points, param_value, {}, &CurvePoint::x);
    const CurvePoint& left = *(after - 1);
    const CurvePoint& right = *after;
    const double part = (param_value - left.x) / (right.x - left.x);
    if (target == CurveTarget::low_pass_hz || target == CurveTarget::high_pass_hz) {
        const double low = std::log2(left.y);
        return std::exp2(low + ((std::log2(right.y) - low) * part));
    }
    return left.y + ((right.y - left.y) * part);
}

// The voice values of the curves of an event for the parameter values
// `params`. `points_of(curve)` gives the points of a curve. The dB and the
// semitones of all curves add; the lowest low-pass and the highest
// high-pass cutoff win.
template <class PointsOf>
CurveValues evaluate_curves(std::span<const EventCurve> curves, const PointsOf& points_of,
                            const InstanceParams& params) noexcept {
    CurveValues values;
    const std::span<const ParamState> states(params.values);
    for (const EventCurve& curve : curves) {
        const double value = curve_value(points_of(curve), curve.target, states[curve.param].value);
        switch (curve.target) {
        case CurveTarget::volume_db:
            values.volume_db += value;
            break;
        case CurveTarget::pitch_semitones:
            values.pitch_semitones += value;
            break;
        case CurveTarget::low_pass_hz:
            values.low_pass_hz =
                values.low_pass_hz == 0.0 ? value : std::min(values.low_pass_hz, value);
            break;
        case CurveTarget::high_pass_hz:
            values.high_pass_hz = std::max(values.high_pass_hz, value);
            break;
        }
    }
    return values;
}

} // namespace rakit::audio
