#include "core/panner.hpp"

#include "core/curves.hpp"
#include "core/parameters.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>

namespace rakit::audio {
namespace {

const double pi = std::acos(-1.0);

double dot(const Vector3& a, const Vector3& b) noexcept {
    return (a.x * b.x) + (a.y * b.y) + (a.z * b.z);
}

Vector3 cross(const Vector3& a, const Vector3& b) noexcept {
    return {.x = (a.y * b.z) - (a.z * b.y),
            .y = (a.z * b.x) - (a.x * b.z),
            .z = (a.x * b.y) - (a.y * b.x)};
}

Vector3 minus(const Vector3& a, const Vector3& b) noexcept {
    return {.x = a.x - b.x, .y = a.y - b.y, .z = a.z - b.z};
}

Vector3 scaled(const Vector3& a, double factor) noexcept {
    return {.x = a.x * factor, .y = a.y * factor, .z = a.z * factor};
}

// The length, also of a vector whose squared length is too large for a
// double.
double length_of(const Vector3& a) noexcept {
    return std::hypot(a.x, a.y, a.z);
}

// The linear gain of a volume in decibels, in double.
double gain_of(double volume_db) noexcept {
    constexpr double decibels_per_tenfold = 20.0;
    return std::pow(10.0, volume_db / decibels_per_tenfold);
}

// A speaker on the circle around the listener: its angle from straight
// ahead in degrees (to the right, from 0 to 360) and its output channel.
struct Speaker {
    double degrees;
    std::uint32_t channel;
};

// The two speakers of stereo. Stereo pans with the sine law, not on the
// circle.
constexpr std::array<Speaker, 2> speakers_stereo{{
    {.degrees = 330.0, .channel = 0},
    {.degrees = 30.0, .channel = 1},
}};
// The speakers of 5.1 and 7.1 that 3D sounds use, by angle: no center and
// no low frequency channel.
constexpr std::array<Speaker, 4> speakers_5_1{{
    {.degrees = 30.0, .channel = 1},
    {.degrees = 110.0, .channel = 5},
    {.degrees = 250.0, .channel = 4},
    {.degrees = 330.0, .channel = 0},
}};
constexpr std::array<Speaker, 6> speakers_7_1{{
    {.degrees = 30.0, .channel = 1},
    {.degrees = 90.0, .channel = 7},
    {.degrees = 150.0, .channel = 5},
    {.degrees = 210.0, .channel = 4},
    {.degrees = 270.0, .channel = 6},
    {.degrees = 330.0, .channel = 0},
}};

// Pans a sound at `degrees` (0 to 360) between the two speakers of
// `speakers` on each side of it, with constant power.
void pan_on_circle(std::span<const Speaker> speakers, double degrees,
                   ChannelGains& gains) noexcept {
    constexpr double full_circle = 360.0;
    // The first speaker after the angle, and the one before it, on the
    // circle.
    std::size_t next = 0;
    while (next < speakers.size() && speakers[next].degrees <= degrees) {
        ++next;
    }
    const Speaker& before = speakers[(next + speakers.size() - 1) % speakers.size()];
    const Speaker& after = speakers[next % speakers.size()];
    const double span = std::fmod(after.degrees - before.degrees + full_circle, full_circle);
    const double part = std::fmod(degrees - before.degrees + full_circle, full_circle) / span;
    const double angle = part * pi / 2.0;
    gains[before.channel] = static_cast<float>(std::cos(angle));
    gains[after.channel] = static_cast<float>(std::sin(angle));
}

} // namespace

std::optional<Orientation> make_orientation(const Vector3& forward, const Vector3& up) noexcept {
    for (const double value : {forward.x, forward.y, forward.z, up.x, up.y, up.z}) {
        if (!std::isfinite(value)) {
            return std::nullopt;
        }
    }
    const double forward_length = length_of(forward);
    const double up_length = length_of(up);
    if (forward_length == 0.0 && up_length == 0.0) {
        return Orientation();
    }
    if (forward_length == 0.0 || up_length == 0.0) {
        return std::nullopt;
    }
    const Vector3 unit_forward = scaled(forward, 1.0 / forward_length);
    // Up without its part along forward.
    const Vector3 square_up = minus(up, scaled(unit_forward, dot(up, unit_forward)));
    const double square_length = length_of(square_up);
    // Directions that are parallel, or so near to it that the rounding of
    // the numbers decides the up direction.
    constexpr double min_part = 1e-6;
    if (!(square_length > min_part * up_length)) {
        return std::nullopt;
    }
    return Orientation{.forward = unit_forward, .up = scaled(square_up, 1.0 / square_length)};
}

ChannelGains pan_gains(const Listener& listener, const Vector3& position,
                       std::uint32_t channel_count) noexcept {
    const Orientation& orientation = listener.orientation;
    const Vector3 right = cross(orientation.forward, orientation.up);
    const Vector3 direction = minus(position, listener.position);
    const double side = dot(direction, right);
    const double ahead = dot(direction, orientation.forward);
    const double horizontal = std::hypot(side, ahead);
    const double length = std::hypot(horizontal, dot(direction, orientation.up));
    // The gains of the direction on the horizontal plane.
    ChannelGains gains{};
    std::span<const Speaker> speakers;
    if (channel_count == 2) {
        speakers = std::span<const Speaker>(speakers_stereo);
        if (horizontal > 0.0) {
            // The sine law: the left-right part of the direction, from -1 to
            // 1, gives an angle from 0 to 90 degrees.
            const double angle = ((side / horizontal) + 1.0) * pi / 4.0;
            gains[0] = static_cast<float>(std::cos(angle));
            gains[1] = static_cast<float>(std::sin(angle));
        }
    } else {
        speakers = channel_count == 6 ? std::span<const Speaker>(speakers_5_1)
                                      : std::span<const Speaker>(speakers_7_1);
        if (horizontal > 0.0) {
            constexpr double full_circle = 360.0;
            double degrees = std::atan2(side, ahead) * 180.0 / pi;
            if (degrees < 0.0) {
                degrees += full_circle;
            }
            pan_on_circle(speakers, degrees, gains);
        }
    }
    // The part of the direction that is not horizontal spreads the sound to
    // all used speakers with equal power, so that the power stays 1.
    const double flat = length > 0.0 ? horizontal / length : 0.0;
    if (flat < 1.0) {
        const double spread = (1.0 - flat) / static_cast<double>(speakers.size());
        for (const Speaker& speaker : speakers) {
            const double gain = static_cast<double>(gains[speaker.channel]);
            gains[speaker.channel] = static_cast<float>(std::sqrt((flat * gain * gain) + spread));
        }
    }
    return gains;
}

double distance_gain(const Attenuation& attenuation, double distance) noexcept {
    switch (attenuation.kind) {
    case AttenuationKind::inverse:
        return attenuation.min_distance /
               std::clamp(distance, attenuation.min_distance, attenuation.max_distance);
    case AttenuationKind::linear:
        return 1.0 - ((std::clamp(distance, attenuation.min_distance, attenuation.max_distance) -
                       attenuation.min_distance) /
                      (attenuation.max_distance - attenuation.min_distance));
    case AttenuationKind::points:
        break;
    }
    return gain_of(curve_value(attenuation.points, CurveTarget::volume_db, distance));
}

double cone_gain(const Cone& cone, const Vector3& position, const Vector3& forward,
                 const Vector3& listener) noexcept {
    const Vector3 to_listener = minus(listener, position);
    const double forward_length = length_of(forward);
    const double distance = length_of(to_listener);
    if (!(forward_length > 0.0) || !(distance > 0.0)) {
        return 1.0;
    }
    const double cosine =
        dot(scaled(forward, 1.0 / forward_length), scaled(to_listener, 1.0 / distance));
    const double degrees = std::acos(std::clamp(cosine, -1.0, 1.0)) * 180.0 / pi;
    const double inner = cone.inner_degrees / 2.0;
    const double outer = cone.outer_degrees / 2.0;
    if (degrees <= inner) {
        return 1.0;
    }
    if (degrees >= outer) {
        return gain_of(cone.outer_volume_db);
    }
    return gain_of(cone.outer_volume_db * (degrees - inner) / (outer - inner));
}

double doppler_ratio(double doppler, double speed_of_sound, const Listener& listener,
                     const Vector3& position, const Vector3& velocity) noexcept {
    constexpr double min_ratio = 0.5;
    constexpr double max_ratio = 2.0;
    // The speeds along the line from the source to the listener (the
    // OpenAL formula).
    const Vector3 line = minus(listener.position, position);
    const double distance = length_of(line);
    if (doppler == 0.0 || !(distance > 0.0)) {
        return 1.0;
    }
    const Vector3 unit_line = scaled(line, 1.0 / distance);
    const double listener_speed = doppler * dot(listener.velocity, unit_line);
    const double source_speed = doppler * dot(velocity, unit_line);
    const double heard = speed_of_sound - listener_speed;
    const double sent = speed_of_sound - source_speed;
    // At or past the speed of sound the formula has no meaning: the limits.
    if (!(sent > 0.0)) {
        return heard > 0.0 ? max_ratio : 1.0;
    }
    if (!(heard > 0.0)) {
        return min_ratio;
    }
    return std::clamp(heard / sent, min_ratio, max_ratio);
}

} // namespace rakit::audio
