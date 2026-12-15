// The 3D panner: the place of a sound and of the listener in, the gains of
// the output channels and the distance, cone and Doppler values out
// (docs/adr/0013-3d-panning-attenuation-doppler-and-cones.md).
#pragma once

#include "core/error.hpp"
#include "core/parameters.hpp"

#include <array>
#include <cstdint>
#include <expected>
#include <span>

namespace rakit::audio {

// A point or a direction in the right-handed space of the game, in the
// units of the game.
struct Vector3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

// True when all three values of `vector` are finite.
[[nodiscard]] bool is_finite(const Vector3& vector) noexcept;

// The two directions of the listener: forward and up, each of length 1 and
// at 90 degrees to each other.
struct Orientation {
    Vector3 forward{.x = 0.0, .y = 0.0, .z = -1.0};
    Vector3 up{.x = 0.0, .y = 1.0, .z = 0.0};
};

// Makes an orientation from a forward and an up direction of any length:
// forward gets length 1, and up turns to 90 degrees from forward. Both zero
// give the default orientation. Gives Error::invalid_argument when only one
// of them is zero, when they are parallel or almost parallel, or when a value
// is not finite.
[[nodiscard]] std::expected<Orientation, Error> make_orientation(const Vector3& forward,
                                                                 const Vector3& upward) noexcept;

// Where the listener is, where it looks, and how it moves.
struct Listener {
    Vector3 position;
    Orientation orientation;
    Vector3 velocity;
};

// The most output channels: 7.1.
constexpr std::uint32_t max_output_channels = 8;

// The gain of each output channel, in the channel order of the context. The
// channels after the channel count are 0.
using ChannelGains = std::array<float, max_output_channels>;

// The gains of a mono sound at `position` for the output layout with
// `channel_count` channels (2, 6 or 8). The squares of the gains add to 1.
// The center and the low frequency channel get no sound.
[[nodiscard]] ChannelGains pan_gains(const Listener& listener, const Vector3& position,
                                     std::uint32_t channel_count) noexcept;

// How the volume of a sound goes down with its distance from the listener.
enum class AttenuationKind : std::uint8_t {
    // min_distance / distance, from min_distance to max_distance.
    inverse,
    // From 1 at min_distance to 0 at max_distance.
    linear,
    // The volume in dB of `points` (x = distance, y = dB).
    points,
};

struct Attenuation {
    AttenuationKind kind = AttenuationKind::inverse;
    double min_distance = 1.0;
    double max_distance = 100.0;
    // For AttenuationKind::points: at least one point, x going up.
    std::span<const CurvePoint> points;
};

// The volume, from 0 to 1, of a sound at `distance` from the listener.
[[nodiscard]] double distance_gain(const Attenuation& attenuation, double distance) noexcept;

// The largest Doppler amount of an event.
constexpr double max_doppler = 10.0;
// A full circle: a cone angle of 360 degrees is no cone.
constexpr double full_cone_degrees = 360.0;

// The sound cone of a source. The angles are full angles in degrees.
struct Cone {
    double inner_degrees = full_cone_degrees;
    double outer_degrees = full_cone_degrees;
    double outer_volume_db = 0.0;
};

// The volume of the cone of a source at `position` that points to
// `forward` (of any length; zero for no direction), heard at `listener`.
[[nodiscard]] double cone_gain(const Cone& cone, const Vector3& position, const Vector3& forward,
                               const Vector3& listener) noexcept;

// The Doppler pitch ratio of a source at `position` that moves with
// `velocity`, heard by `listener`, with the Doppler amount `doppler` and the
// speed of sound `speed_of_sound` (in units of the game per second). It
// stays from 0.5 to 2.
[[nodiscard]] double doppler_ratio(double doppler, double speed_of_sound, const Listener& listener,
                                   const Vector3& position, const Vector3& velocity) noexcept;

// Where a sound source is, how it moves and where it points (zero for no
// direction).
struct SourcePlace {
    Vector3 position;
    Vector3 velocity;
    Vector3 forward;
};

// The 3D settings of an event.
struct SpatialSettings {
    Attenuation attenuation;
    double doppler = 1.0;
    Cone cone;
};

// What the 3D place of a sound changes in its voice.
struct SpatialValues {
    // The share of each output channel.
    ChannelGains pans{};
    // The volume of the distance and the cone, from 0 to 1.
    double gain = 1.0;
    // The Doppler pitch change.
    double doppler_semitones = 0.0;

    friend bool operator==(const SpatialValues&, const SpatialValues&) = default;
};

// The values of a sound of an event with `settings` at `place`, heard by
// `listener`, for an output of `channel_count` channels.
[[nodiscard]] SpatialValues spatial_values(const SpatialSettings& settings,
                                           const Listener& listener, const SourcePlace& place,
                                           std::uint32_t channel_count,
                                           double speed_of_sound) noexcept;

} // namespace rakit::audio
