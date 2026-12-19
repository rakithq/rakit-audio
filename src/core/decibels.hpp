// Volumes in decibels.
#pragma once

#include <algorithm>
#include <cmath>

namespace rakit::audio {

// The linear gain of a volume in decibels.
inline float gain_of_db(double volume_db) noexcept {
    constexpr double decibels_per_tenfold = 20.0;
    constexpr double tenfold = 10.0;
    return static_cast<float>(std::pow(tenfold, volume_db / decibels_per_tenfold));
}

// The volume in decibels of a linear gain, and `floor_db` for a gain under
// that volume, also for 0.
inline float db_of_gain(float gain, float floor_db) noexcept {
    constexpr float decibels_per_tenfold = 20.0F;
    if (!(gain > 0.0F)) {
        return floor_db;
    }
    return std::max(floor_db, decibels_per_tenfold * std::log10(gain));
}

} // namespace rakit::audio
