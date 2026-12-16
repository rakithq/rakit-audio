// The values of a bus that can change while the mix plays.
#pragma once

#include <cstddef>
#include <cstdint>

namespace rakit::audio {

enum class BusValue : std::uint8_t {
    // The volume of the mix file, in dB in a file and as a gain in the mixer.
    volume,
    // The cutoffs of the filters in Hz, 0 for a filter that is off.
    low_pass,
    high_pass,
    // The settings of the reverb (ReverbSettings).
    reverb_decay,
    reverb_damping,
};

constexpr std::size_t bus_value_count = 5;

} // namespace rakit::audio
