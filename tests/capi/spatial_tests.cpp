// Tests of 3D events through the C API: the listener, the place of an
// instance, the pan to the output layout, the distance, the cone and the
// Doppler pitch.
#include "golden_audio.hpp"
#include "golden_wav.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"
#include "wav_bytes.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::matches_golden_wav;
using rakit::test::TestContext;
using rakit::test::TestHost;
using rakit::test::WavEncoding;
using rakit::test::WavSpec;

namespace {

constexpr float tolerance = 1e-5F;

bool near(float value, double expected) {
    return std::fabs(static_cast<double>(value) - expected) < static_cast<double>(tolerance);
}

// Loads `toml` as events.toml, with level.wav: 480 frames of 0.5.
rkau_result load_events(rkau_context* context, TestHost& host, std::string_view toml) {
    host.files.add("level.wav", rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32},
                                                      std::vector<double>(480, 0.5)));
    host.files.add("events.toml", std::string(toml));
    return rkau_event_file_load(context, "events.toml", 11);
}

rkau_event_id find_event(rkau_context* context, std::string_view name) {
    rkau_event_id event = 0;
    rkau_event_find(context, name.data(), name.size(), &event);
    return event;
}

// Renders `frames` frames of `channels` channels.
std::vector<float> render(rkau_context* context, std::uint32_t frames, std::uint32_t channels) {
    std::vector<float> samples(std::size_t{frames} * channels, 99.0F);
    rkau_context_render(context, samples.data(), frames);
    return samples;
}

rkau_instance_position place_at(float x_value, float y_value, float z_value) {
    rkau_instance_position place{};
    place.struct_size = sizeof(place);
    place.position = rkau_vector3{.x = x_value, .y = y_value, .z = z_value};
    return place;
}

// A looping 3D event "bee" and a looping 2D event "flat", both level.wav.
constexpr std::string_view loop_events = "[events.bee]\nsounds = ['level.wav']\nloop = true\n"
                                         "spatial = {}\n"
                                         "[events.flat]\nsounds = ['level.wav']\nloop = true\n";

} // namespace

TEST_CASE("3D event on the right plays only on the right, at the inverse distance volume") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(load_events(context.get(), host, loop_events) == RKAU_OK);
    rkau_instance bee = 0;
    REQUIRE(rkau_event_play(context.get(), find_event(context.get(), "bee"), &bee) == RKAU_OK);
    const rkau_instance_position place = place_at(4.0F, 0.0F, 0.0F);
    CHECK(rkau_instance_set_position(context.get(), bee, &place) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    const std::vector<float> samples = render(context.get(), 256, 2);
    // min_distance 1 / distance 4.
    CHECK(near(samples[0], 0.0));
    CHECK(near(samples[1], 0.5 / 4.0));
    CHECK(near(samples[510], 0.0));
    CHECK(near(samples[511], 0.5 / 4.0));
}

namespace {

rkau_instance play(rkau_context* context, std::string_view name) {
    rkau_instance instance = 0;
    rkau_event_play(context, find_event(context, name), &instance);
    return instance;
}

rkau_result set_place(rkau_context* context, rkau_instance instance, float x_value, float y_value,
                      float z_value) {
    const rkau_instance_position place = place_at(x_value, y_value, z_value);
    return rkau_instance_set_position(context, instance, &place);
}

// The state of `instance`. A failed call leaves 99, which is no state.
std::uint32_t state_of(rkau_context* context, rkau_instance instance) {
    rkau_instance_state state = 99;
    rkau_instance_get_state(context, instance, &state);
    return state;
}

rkau_listener listener_at(rkau_vector3 position, rkau_vector3 forward, rkau_vector3 upward) {
    rkau_listener listener{};
    listener.struct_size = sizeof(listener);
    listener.position = position;
    listener.forward = forward;
    listener.up = upward;
    return listener;
}

constexpr rkau_vector3 zero{.x = 0.0F, .y = 0.0F, .z = 0.0F};
constexpr rkau_vector3 plus_x{.x = 1.0F, .y = 0.0F, .z = 0.0F};
constexpr rkau_vector3 plus_y{.x = 0.0F, .y = 1.0F, .z = 0.0F};
constexpr rkau_vector3 minus_z{.x = 0.0F, .y = 0.0F, .z = -1.0F};

// A context with `channels` output channels.
rkau_context_desc desc_with_channels(TestHost& host, std::uint32_t channels) {
    rkau_context_desc desc = host.context_desc();
    desc.channel_count = channels;
    return desc;
}

} // namespace

TEST_CASE("3D place set does not change a 2D event") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(load_events(context.get(), host, loop_events) == RKAU_OK);
    const rkau_instance flat = play(context.get(), "flat");
    CHECK(set_place(context.get(), flat, 4.0F, 0.0F, 0.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    const std::vector<float> samples = render(context.get(), 64, 2);
    CHECK(near(samples[0], 0.5));
    CHECK(near(samples[1], 0.5));
}

TEST_CASE("3D event with no place plays at 0,0,0 with equal power") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(load_events(context.get(), host, loop_events) == RKAU_OK);
    REQUIRE(play(context.get(), "bee") != 0);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    const std::vector<float> samples = render(context.get(), 64, 2);
    CHECK(near(samples[0], 0.5 * std::sqrt(0.5)));
    CHECK(near(samples[1], 0.5 * std::sqrt(0.5)));
}

TEST_CASE("3D listener applies at the next update and turns the pan") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(load_events(context.get(), host, loop_events) == RKAU_OK);
    const rkau_instance bee = play(context.get(), "bee");
    REQUIRE(set_place(context.get(), bee, 4.0F, 0.0F, 0.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    render(context.get(), 256, 2);
    // Looking along +X: the bee at 4,0,0 is ahead.
    const rkau_listener listener = listener_at(zero, plus_x, plus_y);
    REQUIRE(rkau_listener_set(context.get(), &listener) == RKAU_OK);
    std::vector<float> samples = render(context.get(), 64, 2);
    CHECK(near(samples[0], 0.0));
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    // After the 5 ms ramp of 240 frames.
    render(context.get(), 256, 2);
    samples = render(context.get(), 64, 2);
    CHECK(near(samples[0], 0.5 / 4.0 * std::sqrt(0.5)));
    CHECK(near(samples[1], 0.5 / 4.0 * std::sqrt(0.5)));
}

TEST_CASE("3D listener place sets the distance and the direction") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(load_events(context.get(), host, loop_events) == RKAU_OK);
    REQUIRE(set_place(context.get(), play(context.get(), "bee"), 4.0F, 0.0F, 0.0F) == RKAU_OK);
    // A listener at 3,0,0 that looks along -Z: the bee is 1 to the right.
    const rkau_listener moved =
        listener_at(rkau_vector3{.x = 3.0F, .y = 0.0F, .z = 0.0F}, minus_z, plus_y);
    REQUIRE(rkau_listener_set(context.get(), &moved) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    const std::vector<float> samples = render(context.get(), 64, 2);
    CHECK(near(samples[0], 0.0));
    CHECK(near(samples[1], 0.5));
}

TEST_CASE("3D place after the start applies at the next update with a 5 ms ramp") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(load_events(context.get(), host, loop_events) == RKAU_OK);
    const rkau_instance bee = play(context.get(), "bee");
    REQUIRE(set_place(context.get(), bee, 1.0F, 0.0F, 0.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    render(context.get(), 64, 2);
    REQUIRE(set_place(context.get(), bee, -1.0F, 0.0F, 0.0F) == RKAU_OK);
    std::vector<float> samples = render(context.get(), 64, 2);
    CHECK(near(samples[1], 0.5));
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    samples = render(context.get(), 480, 2);
    // Frame N has N + 1 steps of the 240 frames of the ramp.
    for (const std::uint32_t frame : {0U, 119U, 239U, 300U}) {
        const double part = std::fmin((frame + 1) / 240.0, 1.0);
        CHECK(near(samples[std::size_t{frame} * 2], 0.5 * part));
        CHECK(near(samples[(std::size_t{frame} * 2) + 1], 0.5 * (1.0 - part)));
    }
}

TEST_CASE("3D pan ramp goes on over the render calls") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(load_events(context.get(), host, loop_events) == RKAU_OK);
    const rkau_instance bee = play(context.get(), "bee");
    REQUIRE(set_place(context.get(), bee, 1.0F, 0.0F, 0.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    render(context.get(), 64, 2);
    REQUIRE(set_place(context.get(), bee, -1.0F, 0.0F, 0.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    // Calls of 50 frames: the ramp of 240 frames ends inside the fifth one.
    for (std::uint32_t frame = 0; frame < 300;) {
        const std::vector<float> samples = render(context.get(), 50, 2);
        for (std::size_t index = 0; index < 50; ++index, ++frame) {
            const double part = std::fmin((frame + 1) / 240.0, 1.0);
            CHECK(near(samples[index * 2], 0.5 * part));
            CHECK(near(samples[(index * 2) + 1], 0.5 * (1.0 - part)));
        }
    }
}

namespace {

// The output of the bee at -110 degrees (behind on the left) at distance 1,
// in a context with `channels` output channels.
std::vector<float> bee_behind_left(TestHost& host, std::uint32_t channels) {
    const TestContext context(desc_with_channels(host, channels));
    if (!context.ok() || load_events(context.get(), host, loop_events) != RKAU_OK) {
        return {};
    }
    const double radians = -110.0 * std::acos(-1.0) / 180.0;
    set_place(context.get(), play(context.get(), "bee"), static_cast<float>(std::sin(radians)),
              0.0F, static_cast<float>(-std::cos(radians)));
    rkau_context_update(context.get(), 0.01F);
    return render(context.get(), 64, channels);
}

} // namespace

TEST_CASE("3D pan in 5.1 uses the nearest speaker and not center or LFE") {
    TestHost host;
    const std::vector<float> samples = bee_behind_left(host, 6);
    REQUIRE(samples.size() == std::size_t{64} * 6);
    // -110 degrees is the back left speaker.
    CHECK(near(samples[4], 0.5));
    for (const std::size_t channel : {0U, 1U, 2U, 3U, 5U}) {
        CHECK(near(samples[channel], 0.0));
    }
}

TEST_CASE("3D pan in 7.1 uses the two nearest speakers and not center or LFE") {
    TestHost host;
    const std::vector<float> samples = bee_behind_left(host, 8);
    REQUIRE(samples.size() == std::size_t{64} * 8);
    // Between side left (-90) and back left (-150): a third of the way.
    const double angle = (20.0 / 60.0) * std::acos(-1.0) / 2.0;
    for (std::size_t frame = 0; frame < 64; ++frame) {
        const std::span<const float> channels = std::span(samples).subspan(frame * 8, 8);
        CHECK(near(channels[6], 0.5 * std::cos(angle)));
        CHECK(near(channels[4], 0.5 * std::sin(angle)));
        for (const std::size_t channel : {0U, 1U, 2U, 3U, 5U, 7U}) {
            CHECK(near(channels[channel], 0.0));
        }
    }
}

TEST_CASE("3D attenuation of the event file sets the distance volume") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(
        load_events(context.get(), host,
                    "[events.lin]\nsounds = ['level.wav']\nloop = true\n"
                    "spatial = { attenuation = 'linear', min_distance = 2, max_distance = 10 }\n"
                    "[events.pts]\nsounds = ['level.wav']\nloop = true\n"
                    "spatial.attenuation = [[0, 0], [10, -12]]\n") == RKAU_OK);
    const rkau_instance lin = play(context.get(), "lin");
    REQUIRE(set_place(context.get(), lin, 0.0F, 0.0F, -6.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    std::vector<float> samples = render(context.get(), 64, 2);
    CHECK(near(samples[0], 0.5 * 0.5 * std::sqrt(0.5)));
    rkau_instance_stop(context.get(), lin, 0.0F);
    const rkau_instance pts = play(context.get(), "pts");
    REQUIRE(set_place(context.get(), pts, 0.0F, 0.0F, -5.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    samples = render(context.get(), 64, 2);
    CHECK(near(samples[0], 0.5 * std::pow(10.0, -6.0 / 20.0) * std::sqrt(0.5)));
}

TEST_CASE("3D cone lowers the volume behind the source") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(load_events(context.get(), host,
                        "[events.horn]\nsounds = ['level.wav']\nloop = true\n"
                        "spatial = { cone_inner_degrees = 90, cone_outer_degrees = 180, "
                        "cone_outer_volume_db = -12 }\n") == RKAU_OK);
    const rkau_instance horn = play(context.get(), "horn");
    // At 0,0,-1, pointing away from the listener (-Z).
    rkau_instance_position place = place_at(0.0F, 0.0F, -1.0F);
    place.forward = minus_z;
    REQUIRE(rkau_instance_set_position(context.get(), horn, &place) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    std::vector<float> samples = render(context.get(), 64, 2);
    CHECK(near(samples[0], 0.5 * std::pow(10.0, -12.0 / 20.0) * std::sqrt(0.5)));
    // Pointing to the listener (+Z).
    place.forward = rkau_vector3{.x = 0.0F, .y = 0.0F, .z = 3.0F};
    REQUIRE(rkau_instance_set_position(context.get(), horn, &place) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    render(context.get(), 256, 2);
    samples = render(context.get(), 64, 2);
    CHECK(near(samples[0], 0.5 * std::sqrt(0.5)));
}

namespace {

// Loads ramp.wav (frame N has the value N / 4800) and `toml`.
rkau_result load_ramp_events(rkau_context* context, TestHost& host, std::string_view toml) {
    std::vector<double> ramp(4800);
    for (std::size_t index = 0; index < ramp.size(); ++index) {
        ramp[index] = static_cast<double>(index) / 4800.0;
    }
    host.files.add("ramp.wav",
                   rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32}, ramp));
    host.files.add("events.toml", std::string(toml));
    return rkau_event_file_load(context, "events.toml", 11);
}

// The play speed of the left channel of the next frames: the change of the
// ramp value over 8 frames, as a ratio to the normal speed.
double play_speed(rkau_context* context, double scale) {
    const std::vector<float> samples = render(context, 32, 2);
    return static_cast<double>(samples[40] - samples[24]) * 4800.0 / 8.0 / scale;
}

} // namespace

TEST_CASE("3D Doppler changes the play speed of a moving source") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(load_ramp_events(context.get(), host,
                             "[events.car]\nsounds = ['ramp.wav']\nspatial = {}\n"
                             "[events.slow]\nsounds = ['ramp.wav']\n"
                             "spatial = { doppler = 0.5 }\n") == RKAU_OK);
    // Ahead at distance 1 (gain 1 * sqrt(0.5) on the left), coming to the
    // listener at a tenth of the speed of sound: 343 / (343 - 34.3).
    const rkau_instance car = play(context.get(), "car");
    rkau_instance_position place = place_at(0.0F, 0.0F, -1.0F);
    place.velocity = rkau_vector3{.x = 0.0F, .y = 0.0F, .z = 34.3F};
    REQUIRE(rkau_instance_set_position(context.get(), car, &place) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    CHECK(std::fabs(play_speed(context.get(), std::sqrt(0.5)) - (1.0 / 0.9)) < 1e-3);
    rkau_instance_stop(context.get(), car, 0.0F);
    // Half the amount: 343 / (343 - 17.15).
    const rkau_instance slow = play(context.get(), "slow");
    REQUIRE(rkau_instance_set_position(context.get(), slow, &place) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    CHECK(std::fabs(play_speed(context.get(), std::sqrt(0.5)) - (1.0 / 0.95)) < 1e-3);
}

TEST_CASE("3D Doppler uses the speed of sound of the context and the listener velocity") {
    TestHost host;
    rkau_context_desc desc = host.context_desc();
    desc.speed_of_sound = 100.0F;
    const TestContext context(desc);
    REQUIRE(context.ok());
    REQUIRE(load_ramp_events(context.get(), host,
                             "[events.car]\nsounds = ['ramp.wav']\nspatial = {}\n") == RKAU_OK);
    REQUIRE(set_place(context.get(), play(context.get(), "car"), 0.0F, 0.0F, -1.0F) == RKAU_OK);
    // The listener goes to the source at 25 units per second: 125 / 100.
    rkau_listener listener = listener_at(zero, zero, zero);
    listener.velocity = rkau_vector3{.x = 0.0F, .y = 0.0F, .z = -25.0F};
    REQUIRE(rkau_listener_set(context.get(), &listener) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    CHECK(std::fabs(play_speed(context.get(), std::sqrt(0.5)) - 1.25) < 1e-3);
}

TEST_CASE("3D Doppler pitch and the event pitch stay at most 24 semitones together") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(load_ramp_events(context.get(), host,
                             "[events.car]\nsounds = ['ramp.wav']\npitch_semitones = 18\n"
                             "spatial = {}\n") == RKAU_OK);
    const rkau_instance car = play(context.get(), "car");
    rkau_instance_position place = place_at(0.0F, 0.0F, -1.0F);
    // The Doppler limit 2 is 12 semitones: 18 + 12 is more than 24.
    place.velocity = rkau_vector3{.x = 0.0F, .y = 0.0F, .z = 300.0F};
    REQUIRE(rkau_instance_set_position(context.get(), car, &place) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    const std::vector<float> samples = render(context.get(), 4, 2);
    CHECK(std::fabs((static_cast<double>(samples[2] - samples[0]) * 4800.0 / std::sqrt(0.5)) -
                    4.0) < 1e-3);
}

TEST_CASE("3D event of a stereo sound plays its mono mix") {
    TestHost host;
    const TestContext context(host);
    std::vector<double> frames;
    for (std::size_t index = 0; index < 480; ++index) {
        frames.push_back(0.5);
        frames.push_back(0.25);
    }
    host.files.add("pair.wav",
                   rakit::test::make_wav(
                       WavSpec{.encoding = WavEncoding::float32, .channel_count = 2}, frames));
    host.files.add("events.toml", "[events.pair]\nsounds = ['pair.wav']\nloop = true\n"
                                  "spatial = {}\n");
    REQUIRE(rkau_event_file_load(context.get(), "events.toml", 11) == RKAU_OK);
    REQUIRE(set_place(context.get(), play(context.get(), "pair"), -2.0F, 0.0F, 0.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    const std::vector<float> samples = render(context.get(), 64, 2);
    CHECK(near(samples[0], 0.375 / 2.0));
    CHECK(near(samples[1], 0.0));
}

TEST_CASE("3D filter curve filters the sound before the pan") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(load_events(context.get(), host,
                        "[events.bee]\nsounds = ['level.wav']\nloop = true\nspatial = {}\n"
                        "params.p = { range = [0, 1] }\n"
                        "curves = [{ param = 'p', target = 'low_pass_hz', "
                        "points = [[0, 1000]] }]\n") == RKAU_OK);
    REQUIRE(set_place(context.get(), play(context.get(), "bee"), 3.0F, 0.0F, 0.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    // A constant level passes a low-pass filter: after it settles, all of it
    // is on the right.
    render(context.get(), 4800, 2);
    const std::vector<float> samples = render(context.get(), 64, 2);
    CHECK(std::fabs(samples[0]) < 1e-6F);
    CHECK(std::fabs(static_cast<double>(samples[1]) - (0.5 / 3.0)) < 1e-4);
}

TEST_CASE("3D filter curve takes out what it filters before the pan") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(load_events(context.get(), host,
                        "[events.bee]\nsounds = ['level.wav']\nloop = true\nspatial = {}\n"
                        "params.p = { range = [0, 1] }\n"
                        "curves = [{ param = 'p', target = 'high_pass_hz', "
                        "points = [[0, 1000]] }]\n") == RKAU_OK);
    REQUIRE(set_place(context.get(), play(context.get(), "bee"), 1.0F, 0.0F, 0.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    // A high-pass filter takes out a constant level.
    render(context.get(), 4800, 2);
    const std::vector<float> samples = render(context.get(), 64, 2);
    CHECK(std::fabs(samples[1]) < 1e-4F);
}

TEST_CASE("3D distance volume counts for stop_quietest") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(load_events(context.get(), host,
                        "[events.bee]\nsounds = ['level.wav']\nloop = true\nspatial = {}\n"
                        "max_instances = 2\nat_limit = 'stop_quietest'\n") == RKAU_OK);
    const rkau_instance older = play(context.get(), "bee");
    const rkau_instance newer = play(context.get(), "bee");
    // The newer one is near; with no distance volume the two are equal and
    // the older one would stop.
    REQUIRE(set_place(context.get(), older, 0.0F, 0.0F, -2.0F) == RKAU_OK);
    REQUIRE(set_place(context.get(), newer, 0.0F, 0.0F, -1.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    // The newer one goes far away: at the update after it.
    REQUIRE(set_place(context.get(), newer, 0.0F, 0.0F, -50.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    REQUIRE(play(context.get(), "bee") != 0);
    CHECK(state_of(context.get(), older) == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(state_of(context.get(), newer) == RKAU_INSTANCE_STATE_STOPPING);
}

TEST_CASE("3D place before the start counts for stop_quietest at once") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(load_events(context.get(), host,
                        "[events.bee]\nsounds = ['level.wav']\nloop = true\nspatial = {}\n"
                        "max_instances = 2\nat_limit = 'stop_quietest'\n") == RKAU_OK);
    const rkau_instance older = play(context.get(), "bee");
    const rkau_instance newer = play(context.get(), "bee");
    REQUIRE(set_place(context.get(), newer, 0.0F, 0.0F, -40.0F) == RKAU_OK);
    // No update between: the far place applies at once, so the newer one is
    // the quietest and stops. At equal volumes the older one would stop.
    REQUIRE(play(context.get(), "bee") != 0);
    CHECK(state_of(context.get(), older) == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(state_of(context.get(), newer) == RKAU_INSTANCE_STATE_STOPPING);
}

TEST_CASE("3D attenuation points of an event after curve points are its own") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(load_events(context.get(), host,
                        "[events.engine]\nsounds = ['level.wav']\n"
                        "params.speed = { range = [0, 1] }\n"
                        "curves = [{ param = 'speed', target = 'volume_db', "
                        "points = [[0, -6], [1, 0]] }]\n"
                        "[events.horn]\nsounds = ['level.wav']\nloop = true\n"
                        "spatial.attenuation = [[0, 0], [10, -12]]\n") == RKAU_OK);
    REQUIRE(set_place(context.get(), play(context.get(), "horn"), 0.0F, 0.0F, -5.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    const std::vector<float> samples = render(context.get(), 64, 2);
    CHECK(near(samples[0], 0.5 * std::pow(10.0, -6.0 / 20.0) * std::sqrt(0.5)));
}

TEST_CASE("3D listener set gives errors for bad arguments and changes nothing") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(load_events(context.get(), host, loop_events) == RKAU_OK);
    REQUIRE(set_place(context.get(), play(context.get(), "bee"), 2.0F, 0.0F, 0.0F) == RKAU_OK);
    const rkau_listener good = listener_at(zero, minus_z, plus_y);
    CHECK(rkau_listener_set(nullptr, &good) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_listener_set(context.get(), nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    rkau_listener bad = good;
    bad.struct_size = 4;
    CHECK(rkau_listener_set(context.get(), &bad) == RKAU_ERROR_INVALID_STRUCT_SIZE);
    bad.struct_size = sizeof(rkau_listener) + 4;
    CHECK(rkau_listener_set(context.get(), &bad) == RKAU_ERROR_INVALID_STRUCT_SIZE);
    bad = good;
    bad.position.x = std::nanf("");
    CHECK(rkau_listener_set(context.get(), &bad) == RKAU_ERROR_INVALID_ARGUMENT);
    bad = good;
    bad.velocity.z = HUGE_VALF;
    CHECK(rkau_listener_set(context.get(), &bad) == RKAU_ERROR_INVALID_ARGUMENT);
    bad = listener_at(zero, zero, plus_y);
    CHECK(rkau_listener_set(context.get(), &bad) == RKAU_ERROR_INVALID_ARGUMENT);
    bad = listener_at(zero, minus_z, zero);
    CHECK(rkau_listener_set(context.get(), &bad) == RKAU_ERROR_INVALID_ARGUMENT);
    bad = listener_at(zero, plus_y, rkau_vector3{.x = 0.0F, .y = -2.0F, .z = 0.0F});
    CHECK(rkau_listener_set(context.get(), &bad) == RKAU_ERROR_INVALID_ARGUMENT);
    // Nothing changed: the listener is the default one, so the bee at
    // 2,0,0 is on the right.
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    const std::vector<float> samples = render(context.get(), 64, 2);
    CHECK(near(samples[0], 0.0));
    CHECK(near(samples[1], 0.25));
}

TEST_CASE("3D place set gives errors for bad arguments and changes nothing") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(load_events(context.get(), host, loop_events) == RKAU_OK);
    const rkau_instance bee = play(context.get(), "bee");
    REQUIRE(set_place(context.get(), bee, 2.0F, 0.0F, 0.0F) == RKAU_OK);
    rkau_instance_position place = place_at(-1.0F, 0.0F, 0.0F);
    CHECK(rkau_instance_set_position(nullptr, bee, &place) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_instance_set_position(context.get(), bee, nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_instance_set_position(context.get(), 0, &place) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_instance_set_position(context.get(), bee + 77, &place) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    place.struct_size = 8;
    CHECK(rkau_instance_set_position(context.get(), bee, &place) == RKAU_ERROR_INVALID_STRUCT_SIZE);
    place = place_at(-1.0F, std::nanf(""), 0.0F);
    CHECK(rkau_instance_set_position(context.get(), bee, &place) == RKAU_ERROR_INVALID_ARGUMENT);
    place = place_at(-1.0F, 0.0F, 0.0F);
    place.velocity.y = HUGE_VALF;
    CHECK(rkau_instance_set_position(context.get(), bee, &place) == RKAU_ERROR_INVALID_ARGUMENT);
    place = place_at(-1.0F, 0.0F, 0.0F);
    place.forward.x = -HUGE_VALF;
    CHECK(rkau_instance_set_position(context.get(), bee, &place) == RKAU_ERROR_INVALID_ARGUMENT);
    // Nothing changed: the bee is still at 2,0,0, on the right.
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    const std::vector<float> samples = render(context.get(), 64, 2);
    CHECK(near(samples[0], 0.0));
    CHECK(near(samples[1], 0.25));
}

TEST_CASE("3D place of an instance that ended gives stale handle") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(load_events(context.get(), host, loop_events) == RKAU_OK);
    const rkau_instance bee = play(context.get(), "bee");
    REQUIRE(rkau_instance_stop(context.get(), bee, 0.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    CHECK(set_place(context.get(), bee, 1.0F, 0.0F, 0.0F) == RKAU_ERROR_STALE_HANDLE);
    // As for rkau_instance_set_param, the handle comes first: a bad value on
    // an instance that ended gives stale handle too.
    CHECK(set_place(context.get(), bee, std::nanf(""), 0.0F, 0.0F) == RKAU_ERROR_STALE_HANDLE);
}

TEST_CASE("3D speed of sound of the description must be 0 or more than 0 and finite") {
    TestHost host;
    for (const float speed : {-1.0F, std::nanf(""), HUGE_VALF}) {
        rkau_context_desc desc = host.context_desc();
        desc.speed_of_sound = speed;
        rkau_context* context = nullptr;
        CHECK(rkau_context_create(&desc, &context) == RKAU_ERROR_INVALID_ARGUMENT);
        CHECK(context == nullptr);
    }
}

TEST_CASE("3D moves, listener sets and updates allocate no memory") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(load_events(context.get(), host, loop_events) == RKAU_OK);
    std::vector<float> block(std::size_t{256} * 2);
    const std::size_t before = host.allocator.total_allocations();
    const rkau_instance bee = play(context.get(), "bee");
    bool all_ok = true;
    for (int frame = 0; frame < 20; ++frame) {
        const float offset = static_cast<float>(frame) - 10.0F;
        rkau_listener listener = listener_at(zero, minus_z, plus_y);
        listener.position.z = offset;
        all_ok = all_ok && set_place(context.get(), bee, offset, 1.0F, -3.0F) == RKAU_OK &&
                 rkau_listener_set(context.get(), &listener) == RKAU_OK &&
                 rkau_context_update(context.get(), 1.0F / 60.0F) == RKAU_OK &&
                 rkau_context_render(context.get(), block.data(), 256) == RKAU_OK;
    }
    CHECK(all_ok);
    CHECK(host.allocator.total_allocations() == before);
}

namespace {

// The looping 16-bit tone of the goldens (440 Hz at 0.5) circles the
// listener at distance 2: 7.5 degrees to the right before each block of 256
// frames, 48 blocks (tests/golden/make_goldens.py).
rakit::test::WavAudio circle(TestHost& host, std::uint32_t channels) {
    host.files.add("tone.wav", rakit::test::golden_bytes("input_tone_16bit_mono.wav"));
    host.files.add("events.toml",
                   "[events.tone]\nsounds = ['tone.wav']\nloop = true\nspatial = {}\n");
    const TestContext context(desc_with_channels(host, channels));
    rakit::test::WavAudio audio{.sample_rate = 48000, .channel_count = channels, .samples = {}};
    if (!context.ok() || rkau_event_file_load(context.get(), "events.toml", 11) != RKAU_OK) {
        return audio;
    }
    const rkau_instance tone = play(context.get(), "tone");
    for (int block = 0; block < 48; ++block) {
        const double radians = block * 7.5 * std::acos(-1.0) / 180.0;
        set_place(context.get(), tone, static_cast<float>(2.0 * std::sin(radians)), 0.0F,
                  static_cast<float>(-2.0 * std::cos(radians)));
        rkau_context_update(context.get(), 256.0F / 48000.0F);
        const std::vector<float> samples = render(context.get(), 256, channels);
        audio.samples.insert(audio.samples.end(), samples.begin(), samples.end());
    }
    return audio;
}

} // namespace

TEST_CASE("3D tone that circles the listener matches the stereo and 5.1 goldens") {
    TestHost stereo_host;
    CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "spatial_circle_stereo",
                             circle(stereo_host, 2)));
    TestHost surround_host;
    CHECK(
        matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "spatial_circle_5_1", circle(surround_host, 6)));
}

TEST_CASE("3D new instance in a used slot starts at 0,0,0, not at the old place") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(load_events(context.get(), host, loop_events) == RKAU_OK);
    const rkau_instance first = play(context.get(), "bee");
    set_place(context.get(), first, 4.0F, 0.0F, 0.0F);
    rkau_context_update(context.get(), 0.01F);
    render(context.get(), 64, 2);
    rkau_instance_stop(context.get(), first, 0.0F);
    for (int update = 0; update < 3; ++update) {
        rkau_context_update(context.get(), 0.01F);
        render(context.get(), 64, 2);
    }
    REQUIRE(state_of(context.get(), first) == RKAU_INSTANCE_STATE_ENDED);
    // The new instance takes the slot of the first one. A listener change
    // computes the place values of all 3D instances again.
    REQUIRE(play(context.get(), "bee") != 0);
    const rkau_listener listener = listener_at(zero, minus_z, plus_y);
    REQUIRE(rkau_listener_set(context.get(), &listener) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    const std::vector<float> samples = render(context.get(), 64, 2);
    CHECK(near(samples[0], 0.5 * std::sqrt(0.5)));
    CHECK(near(samples[1], 0.5 * std::sqrt(0.5)));
}

TEST_CASE("3D cone volume counts for stop_quietest") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(load_events(context.get(), host,
                        "[events.horn]\nsounds = ['level.wav']\nloop = true\n"
                        "spatial = { cone_inner_degrees = 60, cone_outer_degrees = 120, "
                        "cone_outer_volume_db = -20 }\n"
                        "max_instances = 2\nat_limit = 'stop_quietest'\n") == RKAU_OK);
    const rkau_instance older = play(context.get(), "horn");
    const rkau_instance newer = play(context.get(), "horn");
    // Both at distance 1; the newer one points away from the listener.
    rkau_instance_position toward = place_at(0.0F, 0.0F, -1.0F);
    toward.forward = rkau_vector3{.x = 0.0F, .y = 0.0F, .z = 1.0F};
    rkau_instance_position away = toward;
    away.forward = minus_z;
    REQUIRE(rkau_instance_set_position(context.get(), older, &toward) == RKAU_OK);
    REQUIRE(rkau_instance_set_position(context.get(), newer, &away) == RKAU_OK);
    REQUIRE(play(context.get(), "horn") != 0);
    CHECK(state_of(context.get(), older) == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(state_of(context.get(), newer) == RKAU_INSTANCE_STATE_STOPPING);
}
