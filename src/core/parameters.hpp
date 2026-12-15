// The game parameters of a sound event, the curves that map a number
// parameter to a voice value, and their limits
// (docs/adr/0012-game-parameters-curves-and-sound-sets.md).
#pragma once

#include <cstdint>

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

// The most parameters of one event, names of one named parameter, curves of
// one event and points of one curve.
constexpr std::uint32_t max_event_params = 8;
constexpr std::uint32_t max_param_values = 32;
constexpr std::uint32_t max_event_curves = 16;
constexpr std::uint32_t max_curve_points = 64;

} // namespace rakit::audio
