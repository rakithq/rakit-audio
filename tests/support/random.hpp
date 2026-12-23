// Random numbers for tests: the same ones in each run.
#pragma once

#include <cstdint>

namespace rakit::test {

// The next number from -1 to 1. `state` starts with any value.
inline double next_random(std::uint32_t& state) {
    state = (state * 1664525U) + 1013904223U;
    return (static_cast<double>(state >> 16U) / 32767.5) - 1.0;
}

} // namespace rakit::test
