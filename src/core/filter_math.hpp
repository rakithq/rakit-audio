// The math of a 2-pole filter for one sample (docs/adr/0010-bus-graph-filters-and-limiter.md).
#pragma once

#include <array>
#include <cstdint>

namespace rakit::audio {

enum class FilterKind : std::uint8_t {
    low_pass,
    high_pass,
};

// The coefficients of the state-variable form of a 2-pole Butterworth
// filter, the same ones for low-pass and high-pass.
struct FilterCoefficients {
    double a1 = 0.0;
    double a2 = 0.0;
    double a3 = 0.0;
};

// The output of the filter for one sample. `state` has the two integrator
// states of its channel, and `damping` is 1 / Q.
template <bool LowPass>
[[nodiscard]] inline double filter_sample(const FilterCoefficients& coefficients, double damping,
                                          std::array<double, 2>& state, double input) noexcept {
    // The two integrators: band-pass out `band`, low-pass out `out`.
    const double rest = input - state[1];
    const double band = (coefficients.a1 * state[0]) + (coefficients.a2 * rest);
    const double out = state[1] + (coefficients.a2 * state[0]) + (coefficients.a3 * rest);
    state[0] = band + band - state[0];
    state[1] = out + out - state[1];
    return LowPass ? out : input - (damping * band) - out;
}

} // namespace rakit::audio
