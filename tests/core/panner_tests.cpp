// Tests of the 3D panner module: positions and an output layout in, channel
// gains and distance, cone and Doppler values out.
#include "core/panner.hpp"
#include "core/parameters.hpp"
#include "rakit_test.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <numbers>
#include <span>

using rakit::audio::ChannelGains;
using rakit::audio::Listener;
using rakit::audio::Orientation;
using rakit::audio::pan_gains;
using rakit::audio::Vector3;

namespace {

constexpr double tolerance = 1e-5;

bool near(double value, double expected) {
    return std::abs(value - expected) < tolerance;
}

// A point at `degrees` from straight ahead (positive to the right) on the
// horizontal plane of the default listener, at distance `distance`.
Vector3 at_angle(double degrees, double distance = 1.0) {
    const double radians = degrees * std::numbers::pi / 180.0;
    return {.x = distance * std::sin(radians), .y = 0.0, .z = -distance * std::cos(radians)};
}

// True when the gains are `expected` for the first channels and 0 after.
bool gains_are(const ChannelGains& gains, std::initializer_list<double> expected) {
    std::size_t channel = 0;
    for (const double value : expected) {
        if (!near(static_cast<double>(std::span(gains)[channel]), value)) {
            return false;
        }
        ++channel;
    }
    for (; channel < gains.size(); ++channel) {
        if (std::span(gains)[channel] != 0.0F) {
            return false;
        }
    }
    return true;
}

} // namespace

TEST_CASE("panner stereo gains follow the sine law of the left-right direction") {
    const Listener listener;
    const double half = std::sqrt(0.5);
    // Ahead, to the right, to the left.
    CHECK(gains_are(pan_gains(listener, at_angle(0.0), 2), {half, half}));
    CHECK(gains_are(pan_gains(listener, at_angle(90.0), 2), {0.0, 1.0}));
    CHECK(gains_are(pan_gains(listener, at_angle(-90.0), 2), {1.0, 0.0}));
    // 30 degrees to the right: the pan value is sin(30) = 0.5, so the angle
    // of the pan law is (0.5 + 1) * 45 = 67.5 degrees.
    CHECK(gains_are(pan_gains(listener, at_angle(30.0, 5.0), 2), {0.3826834, 0.9238795}));
    // Behind sounds like the mirror source in front.
    CHECK(gains_are(pan_gains(listener, at_angle(150.0), 2), {0.3826834, 0.9238795}));
}

TEST_CASE("panner 5.1 gains pan between the two nearest speakers") {
    // Channels: front left -30, front right 30, center, low frequency, back
    // left -110, back right 110 degrees.
    const Listener listener;
    const double half = std::sqrt(0.5);
    CHECK(gains_are(pan_gains(listener, at_angle(0.0), 6), {half, half, 0, 0, 0, 0}));
    CHECK(gains_are(pan_gains(listener, at_angle(30.0), 6), {0, 1, 0, 0, 0, 0}));
    // A quarter of the way from front right (30) to back right (110): the
    // angle of the pan law is 22.5 degrees.
    CHECK(gains_are(pan_gains(listener, at_angle(50.0), 6), {0, 0.9238795, 0, 0, 0, 0.3826834}));
    CHECK(gains_are(pan_gains(listener, at_angle(70.0), 6), {0, half, 0, 0, 0, half}));
    CHECK(gains_are(pan_gains(listener, at_angle(180.0), 6), {0, 0, 0, 0, half, half}));
    CHECK(gains_are(pan_gains(listener, at_angle(-110.0), 6), {0, 0, 0, 0, 1, 0}));
    CHECK(gains_are(pan_gains(listener, at_angle(-70.0), 6), {half, 0, 0, 0, half, 0}));
}

TEST_CASE("panner 7.1 gains pan between the two nearest speakers") {
    // Channels: front left -30, front right 30, center, low frequency, back
    // left -150, back right 150, side left -90, side right 90 degrees.
    const Listener listener;
    const double half = std::sqrt(0.5);
    CHECK(gains_are(pan_gains(listener, at_angle(0.0), 8), {half, half, 0, 0, 0, 0, 0, 0}));
    CHECK(gains_are(pan_gains(listener, at_angle(60.0), 8), {0, half, 0, 0, 0, 0, 0, half}));
    CHECK(gains_are(pan_gains(listener, at_angle(90.0), 8), {0, 0, 0, 0, 0, 0, 0, 1}));
    CHECK(gains_are(pan_gains(listener, at_angle(120.0), 8), {0, 0, 0, 0, 0, half, 0, half}));
    CHECK(gains_are(pan_gains(listener, at_angle(180.0), 8), {0, 0, 0, 0, half, half, 0, 0}));
    CHECK(gains_are(pan_gains(listener, at_angle(-165.0), 8),
                    {0, 0, 0, 0, 0.9238795, 0.3826834, 0, 0}));
    CHECK(gains_are(pan_gains(listener, at_angle(-60.0), 8), {half, 0, 0, 0, 0, 0, half, 0}));
}

TEST_CASE("panner gains keep constant power across the circle") {
    const Listener listener;
    for (const std::uint32_t channels : {2U, 6U, 8U}) {
        for (int degrees = -180; degrees <= 180; degrees += 5) {
            const ChannelGains gains = pan_gains(listener, at_angle(degrees, 3.0), channels);
            double power = 0.0;
            for (const float gain : gains) {
                power += static_cast<double>(gain) * static_cast<double>(gain);
            }
            CHECK(near(power, 1.0));
        }
    }
}

TEST_CASE("panner spreads a sound above, below or at the listener to all used speakers") {
    const Listener listener;
    const double half = std::sqrt(0.5);
    const double sixth = std::sqrt(1.0 / 6.0);
    const Vector3 above{.x = 0.0, .y = 2.0, .z = 0.0};
    const Vector3 below{.x = 0.0, .y = -2.0, .z = 0.0};
    const Vector3 here;
    for (const Vector3& place : {above, below, here}) {
        CHECK(gains_are(pan_gains(listener, place, 2), {half, half}));
        CHECK(gains_are(pan_gains(listener, place, 6), {0.5, 0.5, 0, 0, 0.5, 0.5}));
        CHECK(gains_are(pan_gains(listener, place, 8),
                        {sixth, sixth, 0, 0, sixth, sixth, sixth, sixth}));
    }
    // 45 degrees up on the right: the horizontal part is sqrt(0.5) of the
    // direction, so the power is sqrt(0.5) * (0, 1) + (1 - sqrt(0.5)) * (0.5, 0.5).
    const ChannelGains gains = pan_gains(listener, {.x = 1.0, .y = 1.0, .z = 0.0}, 2);
    CHECK(
        gains_are(gains, {std::sqrt((1.0 - half) / 2.0), std::sqrt(half + ((1.0 - half) / 2.0))}));
}

TEST_CASE("panner uses the place and the directions of the listener") {
    // At 10,0,0, looking along +X, with up +Y: +Z is on the right.
    const Listener listener{
        .position = {.x = 10.0, .y = 0.0, .z = 0.0},
        .orientation =
            {
                .forward = {.x = 1.0, .y = 0.0, .z = 0.0},
                .up = {.x = 0.0, .y = 1.0, .z = 0.0},
            },
        .velocity = Vector3(),
    };
    CHECK(gains_are(pan_gains(listener, {.x = 10.0, .y = 0.0, .z = 4.0}, 2), {0.0, 1.0}));
    CHECK(gains_are(pan_gains(listener, {.x = 10.0, .y = 0.0, .z = -4.0}, 2), {1.0, 0.0}));
    CHECK(gains_are(pan_gains(listener, {.x = 0.0, .y = 0.0, .z = 0.0}, 6),
                    {0, 0, 0, 0, std::sqrt(0.5), std::sqrt(0.5)}));
}

TEST_CASE("panner orientation normalizes forward and turns up to 90 degrees from it") {
    using rakit::audio::make_orientation;
    const auto same = [](const Vector3& first, const Vector3& second) {
        return near(first.x, second.x) && near(first.y, second.y) && near(first.z, second.z);
    };
    const auto made =
        make_orientation({.x = 0.0, .y = 0.0, .z = -5.0}, {.x = 0.0, .y = 1.0, .z = -1.0});
    REQUIRE(made.has_value());
    CHECK(same(made->forward, {.x = 0.0, .y = 0.0, .z = -1.0}));
    CHECK(same(made->up, {.x = 0.0, .y = 1.0, .z = 0.0}));
    const auto turned =
        make_orientation({.x = 3.0, .y = 0.0, .z = 4.0}, {.x = 0.0, .y = 7.0, .z = 0.0});
    REQUIRE(turned.has_value());
    CHECK(same(turned->forward, {.x = 0.6, .y = 0.0, .z = 0.8}));
    CHECK(same(turned->up, {.x = 0.0, .y = 1.0, .z = 0.0}));
    // Both zero: the default orientation.
    const auto zero = make_orientation(Vector3(), Vector3());
    REQUIRE(zero.has_value());
    CHECK(same(zero->forward, Orientation().forward));
    CHECK(same(zero->up, Orientation().up));
}

TEST_CASE("panner orientation refuses one zero direction, parallel directions and bad numbers") {
    using rakit::audio::make_orientation;
    const Vector3 forward{.x = 0.0, .y = 0.0, .z = -1.0};
    const Vector3 upward{.x = 0.0, .y = 1.0, .z = 0.0};
    const double infinity = std::numeric_limits<double>::infinity();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    CHECK(!make_orientation({}, upward).has_value());
    CHECK(!make_orientation(forward, {}).has_value());
    CHECK(!make_orientation(forward, {.x = 0.0, .y = 0.0, .z = 2.0}).has_value());
    CHECK(!make_orientation(forward, {.x = 0.0, .y = 0.0, .z = -3.0}).has_value());
    CHECK(!make_orientation({.x = nan, .y = 0.0, .z = -1.0}, upward).has_value());
    CHECK(!make_orientation(forward, {.x = 0.0, .y = infinity, .z = 0.0}).has_value());
    CHECK(make_orientation(forward, upward).has_value());
    // So near to parallel that the rounding decides the up direction.
    CHECK(!make_orientation(forward, {.x = 0.0, .y = 1e-8, .z = -1.0}).has_value());
    CHECK(make_orientation(forward, {.x = 0.0, .y = 1e-3, .z = -1.0}).has_value());
}

TEST_CASE("panner distance gain follows the inverse, linear and point attenuation") {
    using rakit::audio::Attenuation;
    using rakit::audio::AttenuationKind;
    using rakit::audio::CurvePoint;
    using rakit::audio::distance_gain;
    // Inverse: min / distance, 1 inside min, the max value after max.
    const Attenuation inverse{
        .kind = AttenuationKind::inverse,
        .min_distance = 2.0,
        .max_distance = 10.0,
        .points = {},
    };
    CHECK(near(distance_gain(inverse, 0.0), 1.0));
    CHECK(near(distance_gain(inverse, 2.0), 1.0));
    CHECK(near(distance_gain(inverse, 4.0), 0.5));
    CHECK(near(distance_gain(inverse, 10.0), 0.2));
    CHECK(near(distance_gain(inverse, 50.0), 0.2));
    // Linear: 1 at min to 0 at max.
    const Attenuation linear{
        .kind = AttenuationKind::linear,
        .min_distance = 2.0,
        .max_distance = 10.0,
        .points = {},
    };
    CHECK(near(distance_gain(linear, 1.0), 1.0));
    CHECK(near(distance_gain(linear, 6.0), 0.5));
    CHECK(near(distance_gain(linear, 8.0), 0.25));
    CHECK(distance_gain(linear, 10.0) == 0.0);
    CHECK(distance_gain(linear, 20.0) == 0.0);
    // Points: a straight line in dB, the first and the last value outside.
    const std::array points{
        CurvePoint{.x = 1.0, .y = 0.0},
        CurvePoint{.x = 10.0, .y = -6.0},
        CurvePoint{.x = 20.0, .y = -20.0},
    };
    const Attenuation custom{
        .kind = AttenuationKind::points,
        .min_distance = 1.0,
        .max_distance = 100.0,
        .points = points,
    };
    CHECK(near(distance_gain(custom, 0.0), 1.0));
    CHECK(near(distance_gain(custom, 5.5), std::pow(10.0, -3.0 / 20.0)));
    CHECK(near(distance_gain(custom, 15.0), std::pow(10.0, -13.0 / 20.0)));
    CHECK(near(distance_gain(custom, 100.0), 0.1));
}

TEST_CASE("panner cone gain is full inside, outer outside, a line in dB between") {
    using rakit::audio::Cone;
    using rakit::audio::cone_gain;
    const Vector3 source;
    const Vector3 forward{.x = 0.0, .y = 0.0, .z = -2.0};
    const Cone cone{.inner_degrees = 60.0, .outer_degrees = 120.0, .outer_volume_db = -12.0};
    CHECK(near(cone_gain(cone, source, forward, at_angle(20.0, 3.0)), 1.0));
    CHECK(near(cone_gain(cone, source, forward, at_angle(-30.0, 3.0)), 1.0));
    CHECK(near(cone_gain(cone, source, forward, at_angle(45.0, 3.0)), std::pow(10.0, -6.0 / 20.0)));
    CHECK(
        near(cone_gain(cone, source, forward, at_angle(-60.0, 3.0)), std::pow(10.0, -12.0 / 20.0)));
    CHECK(
        near(cone_gain(cone, source, forward, at_angle(180.0, 3.0)), std::pow(10.0, -12.0 / 20.0)));
    // Above the source, 90 degrees from forward.
    CHECK(near(cone_gain(cone, source, forward, {.x = 0.0, .y = 5.0, .z = 0.0}),
               std::pow(10.0, -12.0 / 20.0)));
    // The listener at the source, or a source with no direction: full.
    CHECK(near(cone_gain(cone, source, forward, source), 1.0));
    CHECK(near(cone_gain(cone, source, {}, at_angle(180.0, 3.0)), 1.0));
    // A cone at another place: the angle is from the source.
    const Vector3 away{.x = 100.0, .y = 0.0, .z = 0.0};
    CHECK(near(cone_gain(cone, away, forward, {.x = 100.0, .y = 0.0, .z = -1.0}), 1.0));
    CHECK(near(cone_gain(cone, away, forward, {.x = 100.0, .y = 0.0, .z = 1.0}),
               std::pow(10.0, -12.0 / 20.0)));
    // The same inner and outer angle: a step at half of it.
    const Cone step{.inner_degrees = 90.0, .outer_degrees = 90.0, .outer_volume_db = -96.0};
    CHECK(near(cone_gain(step, source, forward, at_angle(44.0)), 1.0));
    CHECK(near(cone_gain(step, source, forward, at_angle(46.0)), std::pow(10.0, -96.0 / 20.0)));
    // The default cone: full in all directions.
    CHECK(near(cone_gain(Cone(), source, forward, at_angle(180.0)), 1.0));
}

TEST_CASE("panner Doppler ratio follows the speeds along the line, from 0.5 to 2") {
    using rakit::audio::doppler_ratio;
    constexpr double sound = 343.0;
    const Listener still;
    const Vector3 ahead{.x = 0.0, .y = 0.0, .z = -10.0};
    const auto toward = [](double speed) { return Vector3{.x = 0.0, .y = 0.0, .z = speed}; };
    // A source that comes nearer at a tenth of the speed of sound: 343 / (343 - 34.3).
    CHECK(near(doppler_ratio(1.0, sound, still, ahead, toward(34.3)), 1.0 / 0.9));
    CHECK(near(doppler_ratio(1.0, sound, still, ahead, toward(-34.3)), 1.0 / 1.1));
    // Half the Doppler amount: half the speeds.
    CHECK(near(doppler_ratio(0.5, sound, still, ahead, toward(34.3)), 1.0 / 0.95));
    CHECK(near(doppler_ratio(0.0, sound, still, ahead, toward(34.3)), 1.0));
    // A listener that goes to the source: (343 + 34.3) / 343.
    const Listener moving{
        .position = Vector3(),
        .orientation = Orientation(),
        .velocity = {.x = 0.0, .y = 0.0, .z = -34.3},
    };
    CHECK(near(doppler_ratio(1.0, sound, moving, ahead, {}), 1.1));
    // Both, and a speed of sound in other units.
    CHECK(near(doppler_ratio(1.0, 200.0, moving, ahead, toward(34.3)), 234.3 / 165.7));
    // Across the line: no change.
    CHECK(near(doppler_ratio(1.0, sound, still, ahead, {.x = 50.0, .y = 0.0, .z = 0.0}), 1.0));
    // Fast, at or past the speed of sound: the limits.
    CHECK(near(doppler_ratio(1.0, sound, still, ahead, toward(300.0)), 2.0));
    CHECK(near(doppler_ratio(1.0, sound, still, ahead, toward(343.0)), 2.0));
    CHECK(near(doppler_ratio(1.0, sound, still, ahead, toward(1000.0)), 2.0));
    CHECK(near(doppler_ratio(1.0, sound, still, ahead, toward(-1000.0)), 0.5));
    const Listener away{
        .position = Vector3(),
        .orientation = Orientation(),
        .velocity = {.x = 0.0, .y = 0.0, .z = 400.0},
    };
    CHECK(near(doppler_ratio(1.0, sound, away, ahead, {}), 0.5));
    // At the place of the listener there is no line.
    CHECK(near(doppler_ratio(1.0, sound, moving, {}, toward(100.0)), 1.0));
}
