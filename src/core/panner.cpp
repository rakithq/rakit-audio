#include "core/panner.hpp"

#include "core/curves.hpp"
#include "core/error.hpp"
#include "core/parameters.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

namespace rakit::audio {
namespace {

const double half_turn = std::acos(-1.0);
constexpr double degrees_per_half_turn = 180.0;
constexpr double full_circle = 360.0;

double dot(const Vector3& first, const Vector3& second) noexcept {
    return (first.x * second.x) + (first.y * second.y) + (first.z * second.z);
}

Vector3 cross(const Vector3& first, const Vector3& second) noexcept {
    return {
        .x = (first.y * second.z) - (first.z * second.y),
        .y = (first.z * second.x) - (first.x * second.z),
        .z = (first.x * second.y) - (first.y * second.x),
    };
}

Vector3 minus(const Vector3& first, const Vector3& second) noexcept {
    return {.x = first.x - second.x, .y = first.y - second.y, .z = first.z - second.z};
}

Vector3 scaled(const Vector3& vector, double factor) noexcept {
    return {.x = vector.x * factor, .y = vector.y * factor, .z = vector.z * factor};
}

// The length, also of a vector whose squared length is too large for a
// double.
double length_of(const Vector3& vector) noexcept {
    return std::hypot(vector.x, vector.y, vector.z);
}

// The linear gain of a volume in decibels, in double.
double gain_of(double volume_db) noexcept {
    constexpr double decibels_per_tenfold = 20.0;
    constexpr double tenfold = 10.0;
    return std::pow(tenfold, volume_db / decibels_per_tenfold);
}

// A speaker on the circle around the listener: its angle from straight
// ahead in degrees (to the right, from 0 to 360) and its output channel.
struct Speaker {
    double degrees;
    std::uint32_t channel;
};

// The two speakers of stereo. Stereo pans with the sine law, not on the
// circle.
constexpr std::array speakers_stereo{
    Speaker{.degrees = 330.0, .channel = 0},
    Speaker{.degrees = 30.0, .channel = 1},
};
// The speakers of 5.1 and 7.1 that 3D sounds use, by angle: no center and
// no low frequency channel.
constexpr std::array speakers_5_1{
    Speaker{.degrees = 30.0, .channel = 1},
    Speaker{.degrees = 110.0, .channel = 5},
    Speaker{.degrees = 250.0, .channel = 4},
    Speaker{.degrees = 330.0, .channel = 0},
};
constexpr std::array speakers_7_1{
    Speaker{.degrees = 30.0, .channel = 1},  Speaker{.degrees = 90.0, .channel = 7},
    Speaker{.degrees = 150.0, .channel = 5}, Speaker{.degrees = 210.0, .channel = 4},
    Speaker{.degrees = 270.0, .channel = 6}, Speaker{.degrees = 330.0, .channel = 0},
};

// Pans a sound at `degrees` (0 to 360) between the two speakers of
// `speakers` on each side of it, with constant power.
void pan_on_circle(std::span<const Speaker> speakers, double degrees,
                   ChannelGains& gains) noexcept {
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
    const double angle = part * half_turn / 2.0;
    const std::span<float> shares(gains);
    shares[before.channel] = static_cast<float>(std::cos(angle));
    shares[after.channel] = static_cast<float>(std::sin(angle));
}

} // namespace

bool is_finite(const Vector3& vector) noexcept {
    return std::isfinite(vector.x) && std::isfinite(vector.y) && std::isfinite(vector.z);
}

std::expected<Orientation, Error> make_orientation(const Vector3& forward,
                                                   const Vector3& upward) noexcept {
    if (!is_finite(forward) || !is_finite(upward)) {
        return std::unexpected(Error::invalid_argument);
    }
    const double forward_length = length_of(forward);
    const double up_length = length_of(upward);
    if (forward_length == 0.0 && up_length == 0.0) {
        return Orientation();
    }
    if (forward_length == 0.0 || up_length == 0.0) {
        return std::unexpected(Error::invalid_argument);
    }
    const Vector3 unit_forward = scaled(forward, 1.0 / forward_length);
    // Up without its part along forward.
    const Vector3 square_up = minus(upward, scaled(unit_forward, dot(upward, unit_forward)));
    const double square_length = length_of(square_up);
    // Directions that are parallel, or so near to it that the rounding of
    // the numbers decides the up direction.
    constexpr double min_part = 1e-6;
    if (!(square_length > min_part * up_length)) {
        return std::unexpected(Error::invalid_argument);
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
    const std::span<float> shares(gains);
    std::span<const Speaker> speakers;
    if (channel_count == speakers_stereo.size()) {
        speakers = std::span<const Speaker>(speakers_stereo);
        if (horizontal > 0.0) {
            // The sine law: the left-right part of the direction, from -1 to
            // 1, gives an angle from 0 to 90 degrees.
            const double angle = ((side / horizontal) + 1.0) * half_turn / 4.0;
            shares[0] = static_cast<float>(std::cos(angle));
            shares[1] = static_cast<float>(std::sin(angle));
        }
    } else {
        constexpr std::uint32_t channels_5_1 = 6;
        speakers = channel_count == channels_5_1 ? std::span<const Speaker>(speakers_5_1)
                                                 : std::span<const Speaker>(speakers_7_1);
        if (horizontal > 0.0) {
            double degrees = std::atan2(side, ahead) * degrees_per_half_turn / half_turn;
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
            const auto gain = static_cast<double>(shares[speaker.channel]);
            shares[speaker.channel] = static_cast<float>(std::sqrt((flat * gain * gain) + spread));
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
    const double degrees =
        std::acos(std::clamp(cosine, -1.0, 1.0)) * degrees_per_half_turn / half_turn;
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
    if (!(distance > 0.0)) {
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

SpatialValues spatial_values(const SpatialSettings& settings, const Listener& listener,
                             const SourcePlace& place, std::uint32_t channel_count,
                             double speed_of_sound) noexcept {
    constexpr double semitones_per_octave = 12.0;
    const double distance = length_of(minus(place.position, listener.position));
    return SpatialValues{
        .pans = pan_gains(listener, place.position, channel_count),
        .gain = distance_gain(settings.attenuation, distance) *
                cone_gain(settings.cone, place.position, place.forward, listener.position),
        .doppler_semitones = semitones_per_octave *
                             std::log2(doppler_ratio(settings.doppler, speed_of_sound, listener,
                                                     place.position, place.velocity)),
    };
}

} // namespace rakit::audio
