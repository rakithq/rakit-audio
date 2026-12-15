// Volumes in decibels.
#pragma once

#include <cmath>

namespace rakit::audio {

// The linear gain of a volume in decibels.
inline float gain_of_db(double volume_db) noexcept {
    constexpr double decibels_per_tenfold = 20.0;
    constexpr double tenfold = 10.0;
    return static_cast<float>(std::pow(tenfold, volume_db / decibels_per_tenfold));
}

} // namespace rakit::audio
