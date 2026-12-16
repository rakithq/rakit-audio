// The reverb of a bus (docs/adr/0014-reverb-sends-and-ducking.md).
#pragma once

namespace rakit::audio {

// The longest pre-delay of a reverb.
constexpr double max_pre_delay_ms = 200.0;

constexpr double default_decay_seconds = 1.5;
constexpr double default_room_size = 0.5;
constexpr double default_damping = 0.5;
constexpr double default_pre_delay_ms = 10.0;

struct ReverbSettings {
    // The time in which the low frequencies of the tail fall by 60 dB.
    double decay_seconds = default_decay_seconds;
    // The distance between the echoes: 0 is a small room, 1 is a large hall.
    double room_size = default_room_size;
    // How much faster the high frequencies fall: 0 is not faster.
    double damping = default_damping;
    // The time before the first echo, on top of the one of the room size.
    double pre_delay_ms = default_pre_delay_ms;
};

} // namespace rakit::audio
