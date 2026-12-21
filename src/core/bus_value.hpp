// The values of a bus that can change while the mix plays.
#pragma once

#include <cstdint>

namespace rakit::audio {

enum class BusValue : std::uint8_t {
    // The volume of the mix file, in dB in a file and as a gain in the mixer.
    volume,
    // The volume that the game sets for the player, as a gain
    // (rkau_bus_set_volume). It is not in the mix file.
    player_volume,
    // The cutoffs of the filters in Hz, 0 for a filter that is off.
    low_pass,
    high_pass,
    // The settings of the reverb (ReverbSettings).
    reverb_decay,
    reverb_damping,
};

} // namespace rakit::audio
