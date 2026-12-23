// The game parameters of a sound event or a piece of music, the curves that map a number
// parameter to a voice value, and their limits
// (docs/adr/0012-game-parameters-curves-and-sound-sets.md).
#pragma once

#include "core/array.hpp"

#include <array>
#include <cstdint>
#include <span>

namespace rakit::audio {

// The kind of values that a game parameter has.
enum class ParamKind : std::uint8_t {
    // A number in a range.
    number,
    // One name of a list.
    named,
};

// The voice value that a curve sets.
enum class CurveTarget : std::uint8_t {
    volume_db,
    pitch_semitones,
    low_pass_hz,
    high_pass_hz,
};

// One point of a curve: the parameter value and the voice value there.
struct CurvePoint {
    double x = 0.0;
    double y = 0.0;
};

// The cutoff limits of the points of a filter curve. The mixer also keeps
// each cutoff at most at max_cutoff_hz() of the output rate.
constexpr double min_curve_cutoff_hz = 10.0;
constexpr double max_curve_cutoff_hz = 20000.0;

// The most parameters of one event or piece of music, names of one named
// parameter, curves of one event or layer and points of one curve.
constexpr std::uint32_t max_event_params = 8;
constexpr std::uint32_t max_param_values = 32;
constexpr std::uint32_t max_event_curves = 16;
constexpr std::uint32_t max_curve_points = 64;

// One game parameter of a loaded event or piece of music.
struct EventParam {
    // The index of the name of the parameter in ParamNames: the parameter
    // id minus 1.
    std::uint32_t name_index = 0;
    ParamKind kind = ParamKind::number;
    double min = 0.0;
    double max = 0.0;
    double smoothing_seconds = 0.0;
    // The value of the event file, and the value that each play copies: the
    // default, or the value of rkau_event_set_param. For a named parameter,
    // the index of the value in its values.
    double default_value = 0.0;
    double start_value = 0.0;
    // The start value is from rkau_event_set_param.
    bool set = false;
    // The value numbers (ParamNames) of a named parameter, in file order:
    // `value_count` items of the value list of the store from
    // `first_value`.
    std::uint32_t first_value = 0;
    std::uint32_t value_count = 0;
};

// One curve of a loaded event or of a layer of the music.
struct EventCurve {
    // The index of the parameter in the parameters of the event or the piece of
    // music.
    std::uint32_t param = 0;
    CurveTarget target = CurveTarget::volume_db;
    // `point_count` items of the point list of its store from
    // `first_point`, with x going up.
    std::uint32_t first_point = 0;
    std::uint32_t point_count = 0;
};

// Copies `count` curves of `from` from `first` to the end of `curves`, with
// their points in `from_points` to the end of `points`, and moves `first` to
// their new place. Both lists have room for them. A `Curve` is an EventCurve,
// or a data::CurveDefinition of a loaded file.
template <class Curve>
void copy_curves(const Array<Curve>& from, const Array<CurvePoint>& from_points,
                 std::uint32_t& first, std::uint32_t count, Array<EventCurve>& curves,
                 Array<CurvePoint>& points) noexcept {
    const std::span<const Curve> items = from.span().subspan(first, count);
    first = static_cast<std::uint32_t>(curves.size());
    for (const Curve& item : items) {
        EventCurve curve{
            .param = item.param,
            .target = item.target,
            .first_point = item.first_point,
            .point_count = item.point_count,
        };
        copy_items(from_points, curve.first_point, curve.point_count, points);
        curves.push_back_within_capacity(curve);
    }
}

// The value of one game parameter of an instance or a piece of music.
struct ParamState {
    // The index of the name of the parameter in ParamNames, and its kind.
    std::uint32_t name_index = 0;
    ParamKind kind = ParamKind::number;
    // The game set the value: it is not the default of the event file.
    bool set = false;
    // The value that the curves use now, and the value that it moves to. For
    // a named parameter, the index of the value in the parameter of the
    // event, which counts only at the play.
    double value = 0.0;
    double target = 0.0;
    // How far the value moves to the target in one second: the full range
    // over the smoothing time. 0 when the value jumps to the target.
    double speed = 0.0;
};

// The game parameter values of an instance or a piece of music, in the order of
// the parameters of the event or the piece.
struct InstanceParams {
    std::array<ParamState, max_event_params> values{};
    std::uint32_t count = 0;
};

// What the curves of an event give for the parameter values of an instance.
// A cutoff of 0 is no filter.
struct CurveValues {
    double volume_db = 0.0;
    double pitch_semitones = 0.0;
    double low_pass_hz = 0.0;
    double high_pass_hz = 0.0;

    friend bool operator==(const CurveValues&, const CurveValues&) = default;
};

} // namespace rakit::audio
