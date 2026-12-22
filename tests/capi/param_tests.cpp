// Tests of game parameters through the C API: the ids, the values, the
// curves, the smoothing and the sound sets.
#include "global_new_counter.hpp"
#include "golden_audio.hpp"
#include "golden_wav.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"
#include "tone_measure.hpp"
#include "wav_bytes.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::amplitude_of;
using rakit::test::butterworth_gain;
using rakit::test::FilterShape;
using rakit::test::matches_golden_wav;
using rakit::test::TestContext;
using rakit::test::TestHost;
using rakit::test::WavEncoding;
using rakit::test::WavSpec;

namespace {

// A float WAV file of 0.01 seconds with the same value in each frame.
std::string level_wav(double level, std::size_t frames = 480) {
    return rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32},
                                 std::vector<double>(frames, level));
}

// Loads `toml` as events.toml, with the sound files a.wav and b.wav.
rkau_result load_events(rkau_context* context, TestHost& host, std::string_view toml) {
    host.files.add("a.wav", level_wav(0.5));
    host.files.add("b.wav", level_wav(0.25));
    host.files.add("events.toml", std::string(toml));
    return rkau_event_file_load(context, "events.toml", 11);
}

rkau_event_id find_event(rkau_context* context, std::string_view name) {
    rkau_event_id event = 0;
    rkau_event_find(context, name.data(), name.size(), &event);
    return event;
}

// Renders `frames` stereo frames.
std::vector<float> render(rkau_context* context, std::uint32_t frames) {
    std::vector<float> samples(std::size_t{frames} * 2, 99.0F);
    rkau_context_render(context, samples.data(), frames);
    return samples;
}

// The left sample of the frame `frame` of the next `frames` frames.
float left_at(rkau_context* context, std::uint32_t frames, std::uint32_t frame) {
    return render(context, frames)[std::size_t{frame} * 2];
}

// The level of a.wav (0.5) after a volume change of `db`.
float level_at_db(double volume_db) {
    return static_cast<float>(0.5 * std::pow(10.0, volume_db / 20.0));
}

// A looping sine tone at `frequency` (a whole number of periods in 4800
// frames at 48,000 Hz) with the amplitude 0.5, as tone.wav.
void add_tone(TestHost& host, double frequency) {
    std::vector<double> tone(4800);
    for (std::size_t index = 0; index < tone.size(); ++index) {
        tone[index] = 0.5 * std::sin(2.0 * std::numbers::pi * frequency *
                                     static_cast<double>(index) / 48000.0);
    }
    host.files.add("tone.wav",
                   rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32}, tone));
}

// The amplitude of `frequency` in the left channel of the next `frames`
// frames, after `settle` frames that are not measured.
double tone_amplitude(rkau_context* context, double frequency, std::uint32_t settle = 2400,
                      std::uint32_t frames = 4800) {
    render(context, settle);
    const std::vector<float> samples = render(context, frames);
    std::vector<float> left(frames);
    for (std::size_t index = 0; index < left.size(); ++index) {
        left[index] = samples[index * 2];
    }
    // The tone has whole periods in 4800 frames, so the phase at the first
    // measured frame does not change the amplitude.
    return amplitude_of(left, frequency, 0, 48000.0);
}

// The largest absolute sample of `samples`.
float peak_of(const std::vector<float>& samples) {
    float largest = 0.0F;
    for (const float sample : samples) {
        largest = std::fmax(largest, std::fabs(sample));
    }
    return largest;
}

// The samples of one channel of stereo `samples`.
std::vector<float> channel_of(const std::vector<float>& samples, std::size_t channel) {
    std::vector<float> values(samples.size() / 2);
    for (std::size_t index = 0; index < values.size(); ++index) {
        values[index] = samples[(index * 2) + channel];
    }
    return values;
}

// A stereo float WAV file of 4800 frames: 4000 Hz on the left and 1000 Hz
// on the right, both at 0.5.
std::string stereo_tones_wav() {
    std::vector<double> frames;
    for (std::size_t index = 0; index < 4800; ++index) {
        const double time = static_cast<double>(index) / 48000.0;
        frames.push_back(0.5 * std::sin(2.0 * std::numbers::pi * 4000.0 * time));
        frames.push_back(0.5 * std::sin(2.0 * std::numbers::pi * 1000.0 * time));
    }
    return rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32, .channel_count = 2},
                                 frames);
}

rkau_param_id find_param(rkau_context* context, std::string_view name) {
    rkau_param_id param = 0;
    rkau_param_find(context, name.data(), name.size(), &param);
    return param;
}

// A looping event "engine" with a.wav and a volume curve from -6 dB to
// 0 dB over speed 0 to 1, with `smoothing`, and a named parameter "gear".
constexpr std::string_view engine_events =
    "[events.engine]\nsounds = ['a.wav']\nloop = true\n"
    "params.speed = { range = [0, 1], smoothing = SMOOTHING }\n"
    "params.gear = { values = ['low', 'high'] }\n"
    "curves = [{ param = 'speed', target = 'volume_db', points = [[0, -6], [1, 0]] }]\n"
    "[events.horn]\nsounds = ['b.wav']\n";

std::string engine_with_smoothing(double seconds) {
    std::string text(engine_events);
    text.replace(text.find("SMOOTHING"), 9, std::to_string(seconds));
    return text;
}

} // namespace

TEST_CASE("param find gives one id for each parameter name of all loaded events") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load_events(context.get(), host,
                        "[events.car]\nsounds = ['a.wav']\n"
                        "params.speed = { range = [0, 1] }\n"
                        "params.load = { range = [0, 1] }\n"
                        "[events.truck]\nsounds = ['b.wav']\n"
                        "params.speed = { range = [0, 200] }\n") == RKAU_OK);
    const rkau_param_id speed = find_param(context.get(), "speed");
    const rkau_param_id load = find_param(context.get(), "load");
    CHECK(speed != 0);
    CHECK(load != 0);
    CHECK(speed != load);

    rkau_param_id missing = 7;
    CHECK(rkau_param_find(context.get(), "sped", 4, &missing) == RKAU_ERROR_NOT_FOUND);
    CHECK(missing == 0);
}

TEST_CASE("param find keeps the ids of earlier files when a later file has the same name") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load_events(context.get(), host,
                        "[events.car]\nsounds = ['a.wav']\nparams.speed = { range = [0, 1] }\n") ==
            RKAU_OK);
    const rkau_param_id speed = find_param(context.get(), "speed");
    host.files.add("more.toml", "[events.bike]\nsounds = ['b.wav']\n"
                                "params.gear = { values = ['low', 'high'] }\n"
                                "params.speed = { range = [0, 50] }\n");
    REQUIRE(rkau_event_file_load(context.get(), "more.toml", 9) == RKAU_OK);
    CHECK(find_param(context.get(), "speed") == speed);
    CHECK(find_param(context.get(), "gear") != 0);
    CHECK(find_param(context.get(), "gear") != speed);
}

TEST_CASE("param find finds no name of a file that failed to load") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    CHECK(load_events(context.get(), host,
                      "[events.car]\nsounds = ['a.wav']\nparams.speed = { range = [0, 1] }\n"
                      "pick = 'bad'\n") == RKAU_ERROR_INVALID_FILE);
    rkau_param_id param = 7;
    CHECK(rkau_param_find(context.get(), "speed", 5, &param) == RKAU_ERROR_NOT_FOUND);
    CHECK(param == 0);
}

TEST_CASE("param find gives invalid argument for a null context, name or output") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    rkau_param_id param = 7;
    CHECK(rkau_param_find(nullptr, "a", 1, &param) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(param == 0);
    param = 7;
    CHECK(rkau_param_find(context.get(), nullptr, 1, &param) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(param == 0);
    CHECK(rkau_param_find(context.get(), "a", 1, nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("param find value gives one number for each value name of a parameter") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load_events(context.get(), host,
                        "[events.step]\nsounds = ['a.wav']\n"
                        "params.surface = { values = ['stone', 'grass'] }\n"
                        "params.shoe = { values = ['grass', 'boot'] }\n"
                        "[events.slide]\nsounds = ['b.wav']\n"
                        "params.surface = { values = ['snow', 'grass'] }\n") == RKAU_OK);
    const rkau_param_id surface = find_param(context.get(), "surface");
    const rkau_param_id shoe = find_param(context.get(), "shoe");
    const auto value = [&](rkau_param_id param, std::string_view name) {
        std::uint32_t number = 99;
        const rkau_result result =
            rkau_param_find_value(context.get(), param, name.data(), name.size(), &number);
        return result == RKAU_OK ? static_cast<int>(number) : -static_cast<int>(result);
    };
    // Value numbers start at 1, so that 0 is never a value number.
    CHECK(value(surface, "stone") == 1);
    CHECK(value(surface, "grass") == 2);
    CHECK(value(surface, "snow") == 3);
    CHECK(value(shoe, "grass") == 1);
    CHECK(value(shoe, "boot") == 2);
    CHECK(value(shoe, "stone") == -RKAU_ERROR_NOT_FOUND);
    CHECK(value(surface, "") == -RKAU_ERROR_NOT_FOUND);
}

TEST_CASE("param find value gives not found for a number parameter and invalid argument for a "
          "bad id") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load_events(context.get(), host,
                        "[events.car]\nsounds = ['a.wav']\n"
                        "params.speed = { range = [0, 1] }\n") == RKAU_OK);
    const rkau_param_id speed = find_param(context.get(), "speed");
    std::uint32_t number = 99;
    CHECK(rkau_param_find_value(context.get(), speed, "fast", 4, &number) == RKAU_ERROR_NOT_FOUND);
    CHECK(number == 0);
    number = 99;
    CHECK(rkau_param_find_value(context.get(), 0, "fast", 4, &number) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(number == 0);
    CHECK(rkau_param_find_value(context.get(), speed + 1, "fast", 4, &number) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_param_find_value(nullptr, speed, "fast", 4, &number) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_param_find_value(context.get(), speed, nullptr, 4, &number) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_param_find_value(context.get(), speed, "fast", 4, nullptr) ==
          RKAU_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("param curves give the volume of the default value when the game sets nothing") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load_events(context.get(), host,
                        "[events.engine]\nsounds = ['a.wav']\nloop = true\n"
                        "params.speed = { range = [0, 1], default = 0.5 }\n"
                        "curves = [{ param = 'speed', target = 'volume_db', "
                        "points = [[0, -6], [1, 0]] }]\n") == RKAU_OK);
    REQUIRE(rkau_event_play(context.get(), find_event(context.get(), "engine"), nullptr) ==
            RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    // Half way: -3 dB.
    CHECK(std::fabs(left_at(context.get(), 64, 32) - level_at_db(-3.0)) < 1e-5F);

    TestHost other_host;
    const TestContext other(other_host);
    REQUIRE(load_events(other.get(), other_host,
                        "[events.idle]\nsounds = ['a.wav']\nloop = true\n"
                        "params.speed = { range = [0, 1] }\n"
                        "curves = [{ param = 'speed', target = 'volume_db', "
                        "points = [[0, -6], [1, 0]] }]\n") == RKAU_OK);
    REQUIRE(rkau_event_play(other.get(), find_event(other.get(), "idle"), nullptr) == RKAU_OK);
    REQUIRE(rkau_context_update(other.get(), 0.0F) == RKAU_OK);
    CHECK(std::fabs(left_at(other.get(), 64, 32) - level_at_db(-6.0)) < 1e-5F);
}

TEST_CASE("param event set changes the start value of later plays") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load_events(context.get(), host, engine_with_smoothing(0.0)) == RKAU_OK);
    const rkau_event_id engine = find_event(context.get(), "engine");
    const rkau_param_id speed = find_param(context.get(), "speed");
    rkau_instance first = 0;
    REQUIRE(rkau_event_play(context.get(), engine, &first) == RKAU_OK);
    CHECK(rkau_event_set_param(context.get(), engine, speed, 1.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    // The instance that played before the set keeps -6 dB.
    CHECK(std::fabs(left_at(context.get(), 64, 32) - level_at_db(-6.0)) < 1e-5F);
    REQUIRE(rkau_instance_stop(context.get(), first, 0.0F) == RKAU_OK);
    REQUIRE(rkau_event_play(context.get(), engine, nullptr) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    CHECK(std::fabs(left_at(context.get(), 64, 32) - level_at_db(0.0)) < 1e-5F);
}

TEST_CASE("param instance set before the start applies at once, with no smoothing") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load_events(context.get(), host, engine_with_smoothing(10.0)) == RKAU_OK);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), find_event(context.get(), "engine"), &instance) ==
            RKAU_OK);
    CHECK(rkau_instance_set_param(context.get(), instance, find_param(context.get(), "speed"),
                                  0.5F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    CHECK(std::fabs(left_at(context.get(), 64, 32) - level_at_db(-3.0)) < 1e-5F);
}

namespace {

// A context with engine_events and a second file whose event "boat" has
// the parameters "wind" and "gear" (with the value "reverse"), and one
// playing instance of "engine".
// Loads engine_events and more.toml into `context`.
bool load_set_events(rkau_context* context, TestHost& host) {
    host.files.add("more.toml", "[events.boat]\nsounds = ['b.wav']\n"
                                "params.wind = { range = [0, 1] }\n"
                                "params.gear = { values = ['reverse'] }\n");
    return load_events(context, host, engine_with_smoothing(0.0)) == RKAU_OK &&
           rkau_event_file_load(context, "more.toml", 9) == RKAU_OK;
}

std::uint32_t find_value(rkau_context* context, rkau_param_id param, std::string_view name) {
    std::uint32_t value = 0;
    rkau_param_find_value(context, param, name.data(), name.size(), &value);
    return value;
}

rkau_instance play(rkau_context* context, rkau_event_id event) {
    rkau_instance instance = 0;
    rkau_event_play(context, event, &instance);
    return instance;
}

struct SetFixture {
    TestHost host;
    TestContext context{host};
    bool loaded = load_set_events(context.get(), host);
    rkau_event_id engine = find_event(context.get(), "engine");
    rkau_param_id speed = find_param(context.get(), "speed");
    rkau_param_id gear = find_param(context.get(), "gear");
    rkau_param_id wind = find_param(context.get(), "wind");
    std::uint32_t high = find_value(context.get(), gear, "high");
    std::uint32_t reverse = find_value(context.get(), gear, "reverse");
    rkau_instance instance = play(context.get(), engine);

    // The result of the set on the event and on the instance, or
    // RKAU_ERROR_FILE_WRITE when they differ.
    rkau_result set_both(rkau_param_id param, float value) const {
        const rkau_result on_event = rkau_event_set_param(context.get(), engine, param, value);
        const rkau_result on_instance =
            rkau_instance_set_param(context.get(), instance, param, value);
        return on_event == on_instance ? on_event : RKAU_ERROR_FILE_WRITE;
    }
};

} // namespace

TEST_CASE("param set gives invalid argument for a number outside the range") {
    const SetFixture fixture;
    REQUIRE((fixture.loaded && fixture.instance != 0));
    CHECK(fixture.set_both(fixture.speed, 1.5F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(fixture.set_both(fixture.speed, -0.01F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(fixture.set_both(fixture.speed, NAN) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(fixture.set_both(fixture.speed, INFINITY) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(fixture.set_both(fixture.speed, 0.0F) == RKAU_OK);
    CHECK(fixture.set_both(fixture.speed, 1.0F) == RKAU_OK);
}

TEST_CASE("param set gives invalid argument for a value number that the event does not have") {
    const SetFixture fixture;
    REQUIRE((fixture.loaded && fixture.instance != 0));
    CHECK(fixture.set_both(fixture.gear, static_cast<float>(fixture.reverse)) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(fixture.set_both(fixture.gear, 0.5F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(fixture.set_both(fixture.gear, -1.0F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(fixture.set_both(fixture.gear, static_cast<float>(fixture.high)) == RKAU_OK);
}

TEST_CASE("param set gives not found for a parameter of another event and invalid argument for "
          "a bad id") {
    const SetFixture fixture;
    REQUIRE((fixture.loaded && fixture.instance != 0));
    CHECK(fixture.set_both(fixture.wind, 0.0F) == RKAU_ERROR_NOT_FOUND);
    CHECK(fixture.set_both(0, 0.0F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(fixture.set_both(fixture.wind + 1, 0.0F) == RKAU_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("param set gives invalid argument for a bad context, event or handle") {
    const SetFixture fixture;
    rkau_context* context = fixture.context.get();
    CHECK(rkau_event_set_param(nullptr, fixture.engine, fixture.speed, 0.0F) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_event_set_param(context, 0, fixture.speed, 0.0F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_event_set_param(context, 99, fixture.speed, 0.0F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_instance_set_param(nullptr, fixture.instance, fixture.speed, 0.0F) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_instance_set_param(context, 0, fixture.speed, 0.0F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_instance_set_param(context, fixture.instance + 1, fixture.speed, 0.0F) ==
          RKAU_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("param instance set gives stale handle for an instance that ended") {
    const SetFixture fixture;
    rkau_context* context = fixture.context.get();
    REQUIRE(rkau_instance_stop(context, fixture.instance, 0.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context, 0.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context, 0.0F) == RKAU_OK);
    CHECK(rkau_instance_set_param(context, fixture.instance, fixture.speed, 0.0F) ==
          RKAU_ERROR_STALE_HANDLE);
}

TEST_CASE("param set that fails keeps the value that was set before") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load_events(context.get(), host, engine_with_smoothing(0.0)) == RKAU_OK);
    const rkau_event_id engine = find_event(context.get(), "engine");
    const rkau_param_id speed = find_param(context.get(), "speed");
    REQUIRE(rkau_event_set_param(context.get(), engine, speed, 0.5F) == RKAU_OK);
    CHECK(rkau_event_set_param(context.get(), engine, speed, 2.0F) == RKAU_ERROR_INVALID_ARGUMENT);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), engine, &instance) == RKAU_OK);
    CHECK(rkau_instance_set_param(context.get(), instance, speed, NAN) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    CHECK(std::fabs(left_at(context.get(), 64, 32) - level_at_db(-3.0)) < 1e-5F);
}

TEST_CASE("param smoothing moves the value over time and the volume follows the curve") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    // The full range in 1 second.
    REQUIRE(load_events(context.get(), host, engine_with_smoothing(1.0)) == RKAU_OK);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), find_event(context.get(), "engine"), &instance) ==
            RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    CHECK(std::fabs(left_at(context.get(), 480, 400) - level_at_db(-6.0)) < 1e-5F);
    REQUIRE(rkau_instance_set_param(context.get(), instance, find_param(context.get(), "speed"),
                                    1.0F) == RKAU_OK);
    // Each update of 0.25 seconds moves the value by 0.25: -4.5, -3, -1.5
    // and 0 dB, then no more change.
    const std::vector<double> expected_db = {-4.5, -3.0, -1.5, 0.0, 0.0};
    for (const double volume_db : expected_db) {
        REQUIRE(rkau_context_update(context.get(), 0.25F) == RKAU_OK);
        CHECK(std::fabs(left_at(context.get(), 480, 400) - level_at_db(volume_db)) < 1e-5F);
    }
}

TEST_CASE("param change ramps the volume in a straight line over 5 ms") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load_events(context.get(), host, engine_with_smoothing(0.0)) == RKAU_OK);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), find_event(context.get(), "engine"), &instance) ==
            RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    render(context.get(), 64);
    REQUIRE(rkau_instance_set_param(context.get(), instance, find_param(context.get(), "speed"),
                                    1.0F) == RKAU_OK);
    // With no smoothing, the next update sends the new volume.
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    const std::vector<float> samples = render(context.get(), 480);
    const float before = level_at_db(-6.0);
    const float after = level_at_db(0.0);
    // 5 ms is 240 frames at 48,000 Hz; frame N has N + 1 steps of the ramp.
    for (const std::uint32_t frame : {0U, 119U, 238U, 239U, 300U}) {
        const float part = std::fmin(static_cast<float>(frame + 1) / 240.0F, 1.0F);
        CHECK(std::fabs(samples[std::size_t{frame} * 2] - (before + ((after - before) * part))) <
              1e-5F);
    }
}

TEST_CASE("param pitch curve changes the play speed at the start and while it plays") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    // A ramp: frame N has the value N / 4800, so the change from one output
    // frame to the next tells the play speed.
    std::vector<double> ramp(4800);
    for (std::size_t index = 0; index < ramp.size(); ++index) {
        ramp[index] = static_cast<double>(index) / 4800.0;
    }
    host.files.add("ramp.wav",
                   rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32}, ramp));
    host.files.add("events.toml", "[events.siren]\nsounds = ['ramp.wav']\n"
                                  "params.speed = { range = [0, 1], default = 1 }\n"
                                  "curves = [{ param = 'speed', target = 'pitch_semitones', "
                                  "points = [[0, 0], [1, 12]] }]\n");
    REQUIRE(rkau_event_file_load(context.get(), "events.toml", 11) == RKAU_OK);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), find_event(context.get(), "siren"), &instance) ==
            RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    const std::vector<float> fast = render(context.get(), 64);
    CHECK(std::fabs(fast[20] - (20.0F / 4800.0F)) < 1e-6F);
    CHECK(std::fabs(fast[22] - fast[20] - (2.0F / 4800.0F)) < 1e-6F);
    REQUIRE(rkau_instance_set_param(context.get(), instance, find_param(context.get(), "speed"),
                                    0.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    const std::vector<float> slow = render(context.get(), 64);
    // It goes on from frame 128 of the sound at the normal speed.
    CHECK(std::fabs(slow[0] - (128.0F / 4800.0F)) < 1e-6F);
    CHECK(std::fabs(slow[2] - slow[0] - (1.0F / 4800.0F)) < 1e-6F);
}

TEST_CASE("param low-pass curve filters the voice with a Butterworth filter") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    add_tone(host, 4000.0);
    host.files.add("events.toml", "[events.muffled]\nsounds = ['tone.wav']\nloop = true\n"
                                  "params.depth = { range = [0, 1] }\n"
                                  "curves = [{ param = 'depth', target = 'low_pass_hz', "
                                  "points = [[0, 1000], [1, 8000]] }]\n");
    REQUIRE(rkau_event_file_load(context.get(), "events.toml", 11) == RKAU_OK);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), find_event(context.get(), "muffled"), &instance) ==
            RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    const double low = butterworth_gain(FilterShape::low_pass, 4000.0, 1000.0, 48000.0);
    CHECK(std::fabs(tone_amplitude(context.get(), 4000.0) - (0.5 * low)) < 1e-4);
    // Half way in octaves: sqrt(1000 * 8000) Hz.
    REQUIRE(rkau_instance_set_param(context.get(), instance, find_param(context.get(), "depth"),
                                    0.5F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    const double middle =
        butterworth_gain(FilterShape::low_pass, 4000.0, std::sqrt(8000000.0), 48000.0);
    CHECK(std::fabs(tone_amplitude(context.get(), 4000.0) - (0.5 * middle)) < 1e-4);
}

TEST_CASE("param high-pass curve filters the voice with a Butterworth filter") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    add_tone(host, 4000.0);
    host.files.add("events.toml", "[events.thin]\nsounds = ['tone.wav']\nloop = true\n"
                                  "params.depth = { range = [0, 1] }\n"
                                  "curves = [{ param = 'depth', target = 'high_pass_hz', "
                                  "points = [[0, 8000], [1, 1000]] }]\n");
    REQUIRE(rkau_event_file_load(context.get(), "events.toml", 11) == RKAU_OK);
    REQUIRE(rkau_event_play(context.get(), find_event(context.get(), "thin"), nullptr) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    const double high = butterworth_gain(FilterShape::high_pass, 4000.0, 8000.0, 48000.0);
    CHECK(std::fabs(tone_amplitude(context.get(), 4000.0) - (0.5 * high)) < 1e-4);
}

TEST_CASE("param filter curves use the lowest low-pass and the highest high-pass cutoff") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    add_tone(host, 4000.0);
    host.files.add("events.toml", "[events.both]\nsounds = ['tone.wav']\nloop = true\n"
                                  "params.a = { range = [0, 1] }\nparams.b = { range = [0, 1] }\n"
                                  "[[events.both.curves]]\nparam = 'a'\ntarget = 'low_pass_hz'\n"
                                  "points = [[0, 6000]]\n"
                                  "[[events.both.curves]]\nparam = 'b'\ntarget = 'low_pass_hz'\n"
                                  "points = [[0, 3000]]\n"
                                  "[[events.both.curves]]\nparam = 'a'\ntarget = 'high_pass_hz'\n"
                                  "points = [[0, 2000]]\n"
                                  "[[events.both.curves]]\nparam = 'b'\ntarget = 'high_pass_hz'\n"
                                  "points = [[0, 500]]\n");
    REQUIRE(rkau_event_file_load(context.get(), "events.toml", 11) == RKAU_OK);
    REQUIRE(rkau_event_play(context.get(), find_event(context.get(), "both"), nullptr) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    const double expected = 0.5 * butterworth_gain(FilterShape::low_pass, 4000.0, 3000.0, 48000.0) *
                            butterworth_gain(FilterShape::high_pass, 4000.0, 2000.0, 48000.0);
    CHECK(std::fabs(tone_amplitude(context.get(), 4000.0) - expected) < 1e-4);
}

TEST_CASE("param filter cutoff stays at most 0.45 times the output rate") {
    TestHost host;
    rkau_context_desc desc = host.context_desc();
    desc.sample_rate = 16000;
    const TestContext context(desc);
    REQUIRE(context.ok());
    // 2000 Hz at 16,000 Hz: 8 frames for each period.
    std::vector<double> tone(1600);
    for (std::size_t index = 0; index < tone.size(); ++index) {
        tone[index] =
            0.5 * std::sin(2.0 * std::numbers::pi * 2000.0 * static_cast<double>(index) / 16000.0);
    }
    host.files.add("tone.wav",
                   rakit::test::make_wav(
                       WavSpec{.encoding = WavEncoding::float32, .sample_rate = 16000}, tone));
    host.files.add("events.toml", "[events.top]\nsounds = ['tone.wav']\nloop = true\n"
                                  "params.a = { range = [0, 1] }\n"
                                  "curves = [{ param = 'a', target = 'high_pass_hz', "
                                  "points = [[0, 20000]] }]\n");
    REQUIRE(rkau_event_file_load(context.get(), "events.toml", 11) == RKAU_OK);
    REQUIRE(rkau_event_play(context.get(), find_event(context.get(), "top"), nullptr) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    render(context.get(), 800);
    const std::vector<float> samples = render(context.get(), 1600);
    std::vector<float> left(1600);
    for (std::size_t index = 0; index < left.size(); ++index) {
        left[index] = samples[index * 2];
    }
    const double expected = 0.5 * butterworth_gain(FilterShape::high_pass, 2000.0, 7200.0, 16000.0);
    CHECK(std::fabs(amplitude_of(left, 2000.0, 0, 16000.0) - expected) < 1e-4);
}

namespace {

// Footsteps with a sound set for "stone" (0.5, then 0.4 in sequence) and
// "grass" (0.25, then 0.2), "snow" with no set, and `sounds` (0.1).
constexpr std::string_view step_events =
    "[events.step]\nsounds = ['c.wav']\npick = 'sequence'\n"
    "params.surface = { values = ['stone', 'grass', 'snow'] }\n"
    "sound_sets = { param = 'surface', stone = ['a.wav', 'd.wav'], grass = ['b.wav', 'e.wav'] "
    "}\n";

void add_step_files(TestHost& host) {
    host.files.add("c.wav", level_wav(0.1));
    host.files.add("d.wav", level_wav(0.4));
    host.files.add("e.wav", level_wav(0.2));
}

// Plays `event` and gives the left level of its first frames.
float play_level(rkau_context* context, rkau_event_id event) {
    if (rkau_event_play(context, event, nullptr) != RKAU_OK ||
        rkau_context_update(context, 0.0F) != RKAU_OK) {
        return -1.0F;
    }
    const float level = left_at(context, 480, 100);
    rkau_context_update(context, 0.0F);
    return level;
}

} // namespace

TEST_CASE("param sound set of the start value picks the variants of a play") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    add_step_files(host);
    REQUIRE(load_events(context.get(), host, step_events) == RKAU_OK);
    const rkau_event_id step = find_event(context.get(), "step");
    const rkau_param_id surface = find_param(context.get(), "surface");
    // The default is the first value, stone.
    CHECK(play_level(context.get(), step) == 0.5F);
    REQUIRE(rkau_event_set_param(context.get(), step, surface,
                                 static_cast<float>(find_value(context.get(), surface, "grass"))) ==
            RKAU_OK);
    CHECK(play_level(context.get(), step) == 0.25F);
    // A value with no set plays `sounds`.
    REQUIRE(rkau_event_set_param(context.get(), step, surface,
                                 static_cast<float>(find_value(context.get(), surface, "snow"))) ==
            RKAU_OK);
    CHECK(play_level(context.get(), step) == 0.1F);
}

TEST_CASE("param sound sets keep their own pick state") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    add_step_files(host);
    REQUIRE(load_events(context.get(), host, step_events) == RKAU_OK);
    const rkau_event_id step = find_event(context.get(), "step");
    const rkau_param_id surface = find_param(context.get(), "surface");
    const auto set_surface = [&](std::string_view name) {
        return rkau_event_set_param(context.get(), step, surface,
                                    static_cast<float>(find_value(context.get(), surface, name)));
    };
    CHECK(play_level(context.get(), step) == 0.5F);
    REQUIRE(set_surface("grass") == RKAU_OK);
    CHECK(play_level(context.get(), step) == 0.25F);
    REQUIRE(set_surface("stone") == RKAU_OK);
    // The sequence of stone goes on at its second variant.
    CHECK(play_level(context.get(), step) == 0.4F);
    REQUIRE(set_surface("grass") == RKAU_OK);
    CHECK(play_level(context.get(), step) == 0.2F);
}

TEST_CASE("param named value set on a playing instance changes no sound") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    add_step_files(host);
    REQUIRE(load_events(context.get(), host,
                        std::string(step_events) + "[events.step2]\nsounds = ['c.wav']\n") ==
            RKAU_OK);
    const rkau_param_id surface = find_param(context.get(), "surface");
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), find_event(context.get(), "step"), &instance) ==
            RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    CHECK(left_at(context.get(), 64, 10) == 0.5F);
    CHECK(rkau_instance_set_param(
              context.get(), instance, surface,
              static_cast<float>(find_value(context.get(), surface, "grass"))) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    CHECK(left_at(context.get(), 64, 10) == 0.5F);
}

TEST_CASE("param value with no set in an event with no sounds plays no sound") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load_events(context.get(), host,
                        "[events.step]\n"
                        "params.surface = { values = ['stone', 'mud'], default = 'mud' }\n"
                        "sound_sets = { param = 'surface', stone = ['a.wav'] }\n") == RKAU_OK);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), find_event(context.get(), "step"), &instance) ==
            RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    CHECK(left_at(context.get(), 64, 10) == 0.0F);
    rkau_instance_state state = RKAU_INSTANCE_STATE_PLAYING;
    REQUIRE(rkau_instance_get_state(context.get(), instance, &state) == RKAU_OK);
    CHECK(state == RKAU_INSTANCE_STATE_ENDED);
}

TEST_CASE("param jump with no smoothing moves the volume with no click") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    const std::optional<std::string> tone = rakit::test::read_file_bytes(
        std::string(RAKIT_AUDIO_GOLDEN_DIR) + "/input_tone_16bit_mono.wav");
    REQUIRE(tone.has_value());
    host.files.add("tone.wav", *tone);
    host.files.add("events.toml", "[events.tone]\nsounds = ['tone.wav']\n"
                                  "params.speed = { range = [0, 1] }\n"
                                  "curves = [{ param = 'speed', target = 'volume_db', "
                                  "points = [[0, -12], [1, 0]] }]\n");
    REQUIRE(rkau_event_file_load(context.get(), "events.toml", 11) == RKAU_OK);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), find_event(context.get(), "tone"), &instance) ==
            RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    rakit::test::WavAudio audio{
        .sample_rate = rakit::test::default_sample_rate,
        .channel_count = 2,
        .samples = render(context.get(), 4800),
    };
    REQUIRE(rkau_instance_set_param(context.get(), instance, find_param(context.get(), "speed"),
                                    1.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    const std::vector<float> rest = render(context.get(), 9600);
    audio.samples.insert(audio.samples.end(), rest.begin(), rest.end());
    CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "param_jump_stereo", audio));
    // No click: no step between two frames is larger than the steepest
    // step of the tone itself (2 pi 440 / 48000 x 0.5 = 0.029).
    float largest = 0.0F;
    for (std::size_t index = 2; index < audio.samples.size(); index += 2) {
        largest = std::fmax(largest, std::fabs(audio.samples[index] - audio.samples[index - 2]));
    }
    CHECK(largest < 0.03F);
}

TEST_CASE("param curve volume counts for stop_quietest at the instance limit") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load_events(context.get(), host,
                        "[events.engine]\nsounds = ['a.wav']\nloop = true\n"
                        "max_instances = 2\nat_limit = 'stop_quietest'\n"
                        "params.speed = { range = [0, 1] }\n"
                        "curves = [{ param = 'speed', target = 'volume_db', "
                        "points = [[0, -6], [1, 0]] }]\n") == RKAU_OK);
    const rkau_event_id engine = find_event(context.get(), "engine");
    const rkau_param_id speed = find_param(context.get(), "speed");
    const rkau_instance older = play(context.get(), engine);
    const rkau_instance newer = play(context.get(), engine);
    // The older instance is louder: without the curve, the two are equal
    // and the older one would stop.
    REQUIRE(rkau_instance_set_param(context.get(), older, speed, 1.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    REQUIRE(play(context.get(), engine) != 0);
    rkau_instance_state state = RKAU_INSTANCE_STATE_ENDED;
    REQUIRE(rkau_instance_get_state(context.get(), older, &state) == RKAU_OK);
    CHECK(state == RKAU_INSTANCE_STATE_PLAYING);
    REQUIRE(rkau_instance_get_state(context.get(), newer, &state) == RKAU_OK);
    CHECK(state == RKAU_INSTANCE_STATE_STOPPING);
}

TEST_CASE("param curve volume counts for stop_quietest after smoothing moves it") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load_events(context.get(), host,
                        "[events.engine]\nsounds = ['a.wav']\nloop = true\n"
                        "max_instances = 2\nat_limit = 'stop_quietest'\n"
                        "params.speed = { range = [0, 1], smoothing = 1 }\n"
                        "curves = [{ param = 'speed', target = 'volume_db', "
                        "points = [[0, -6], [1, 0]] }]\n") == RKAU_OK);
    const rkau_event_id engine = find_event(context.get(), "engine");
    const rkau_param_id speed = find_param(context.get(), "speed");
    const rkau_instance older = play(context.get(), engine);
    const rkau_instance newer = play(context.get(), engine);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    // After the start, the value moves at the updates.
    REQUIRE(rkau_instance_set_param(context.get(), older, speed, 1.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.5F) == RKAU_OK);
    REQUIRE(play(context.get(), engine) != 0);
    rkau_instance_state state = RKAU_INSTANCE_STATE_ENDED;
    REQUIRE(rkau_instance_get_state(context.get(), newer, &state) == RKAU_OK);
    CHECK(state == RKAU_INSTANCE_STATE_STOPPING);
}

TEST_CASE("param sets, plays and updates allocate no memory, also with the global new counter") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load_events(context.get(), host, engine_with_smoothing(0.5)) == RKAU_OK);
    const rkau_event_id engine = find_event(context.get(), "engine");
    const rkau_param_id speed = find_param(context.get(), "speed");
    std::vector<float> block(std::size_t{256} * 2);
    const std::size_t before = host.allocator.total_allocations();
    const std::size_t new_before = rakit::test::global_new_calls();
    rkau_instance instance = 0;
    REQUIRE(rkau_event_set_param(context.get(), engine, speed, 0.25F) == RKAU_OK);
    REQUIRE(rkau_event_play(context.get(), engine, &instance) == RKAU_OK);
    bool all_ok = true;
    for (int frame = 0; frame < 20; ++frame) {
        const float value = static_cast<float>(frame % 3) / 2.0F;
        all_ok = all_ok &&
                 rkau_instance_set_param(context.get(), instance, speed, value) == RKAU_OK &&
                 rkau_context_update(context.get(), 1.0F / 60.0F) == RKAU_OK &&
                 rkau_context_render(context.get(), block.data(), 256) == RKAU_OK;
    }
    CHECK(all_ok);
    CHECK(host.allocator.total_allocations() == before);
    CHECK(rakit::test::global_new_calls() == new_before);
}

TEST_CASE("param filter curve filters the two channels of a stereo sound on their own") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    host.files.add("stereo.wav", stereo_tones_wav());
    host.files.add("events.toml", "[events.wide]\nsounds = ['stereo.wav']\nloop = true\n"
                                  "params.depth = { range = [0, 1] }\n"
                                  "curves = [{ param = 'depth', target = 'low_pass_hz', "
                                  "points = [[0, 2000]] }]\n");
    REQUIRE(rkau_event_file_load(context.get(), "events.toml", 11) == RKAU_OK);
    REQUIRE(rkau_event_play(context.get(), find_event(context.get(), "wide"), nullptr) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    render(context.get(), 2400);
    const std::vector<float> samples = render(context.get(), 4800);
    const std::vector<float> left = channel_of(samples, 0);
    const std::vector<float> right = channel_of(samples, 1);
    const double left_gain = butterworth_gain(FilterShape::low_pass, 4000.0, 2000.0, 48000.0);
    const double right_gain = butterworth_gain(FilterShape::low_pass, 1000.0, 2000.0, 48000.0);
    CHECK(std::fabs(amplitude_of(left, 4000.0, 0, 48000.0) - (0.5 * left_gain)) < 1e-4);
    CHECK(std::fabs(amplitude_of(right, 1000.0, 0, 48000.0) - (0.5 * right_gain)) < 1e-4);
    CHECK(amplitude_of(left, 1000.0, 0, 48000.0) < 1e-4);
    CHECK(amplitude_of(right, 4000.0, 0, 48000.0) < 1e-4);
}

namespace {

// Plays the ADPCM tone fixture in the compressed mode (it decodes while it
// plays), with a high-pass curve at `cutoff` Hz, or with no curve for 0, and
// gives 2400 frames after the first 2400.
std::vector<float> adpcm_tone(double cutoff) {
    TestHost host;
    const TestContext context(host);
    host.files.add("tone.wav", rakit::test::golden_bytes("input_adpcm_tone_mono.wav"));
    std::string events = "[events.far]\nsounds = ['tone.wav']\nloop = true\n";
    if (cutoff > 0.0) {
        events += "params.depth = { range = [0, 1] }\n"
                  "curves = [{ param = 'depth', target = 'high_pass_hz', points = [[0, " +
                  std::to_string(cutoff) + "]] }]\n";
    }
    host.files.add("events.toml", events);
    if (!context.ok() || rkau_event_file_load(context.get(), "events.toml", 11) != RKAU_OK ||
        rkau_event_play(context.get(), find_event(context.get(), "far"), nullptr) != RKAU_OK ||
        rkau_context_update(context.get(), 0.0F) != RKAU_OK) {
        return {};
    }
    render(context.get(), 2400);
    return render(context.get(), 2400);
}

} // namespace

TEST_CASE("param filter curve filters a sound that decodes while it plays") {
    const std::vector<float> plain = adpcm_tone(0.0);
    const std::vector<float> open = adpcm_tone(10.0);
    const std::vector<float> closed = adpcm_tone(20000.0);
    REQUIRE(plain.size() == 4800);
    REQUIRE(open.size() == 4800);
    REQUIRE(closed.size() == 4800);
    // A high-pass at 10 Hz lets the tone through almost as it is, on both
    // channels; one at 20000 Hz leaves almost nothing.
    CHECK(peak_of(plain) > 0.3F);
    CHECK(std::fabs(peak_of(open) - peak_of(plain)) < 0.03F * peak_of(plain));
    CHECK(open[200] == open[201]);
    CHECK(peak_of(closed) < 0.01F);
}

TEST_CASE("param curve volume and random volume add, and the sum stays at most 24 dB") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    host.files.add("quiet.wav", level_wav(0.01));
    REQUIRE(load_events(context.get(), host,
                        "[events.loud]\nsounds = ['quiet.wav']\nloop = true\nvolume_db = 20\n"
                        "params.boost = { range = [0, 1], default = 1 }\n"
                        "curves = [{ param = 'boost', target = 'volume_db', "
                        "points = [[0, 0], [1, 10]] }]\n"
                        "[events.soft]\nsounds = ['quiet.wav']\nloop = true\nvolume_db = -10\n"
                        "params.boost = { range = [0, 1], default = 1 }\n"
                        "curves = [{ param = 'boost', target = 'volume_db', "
                        "points = [[0, 0], [1, 4]] }]\n") == RKAU_OK);
    rkau_instance loud = 0;
    REQUIRE(rkau_event_play(context.get(), find_event(context.get(), "loud"), &loud) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    // 20 + 10 dB is 30 dB: it stays at 24 dB.
    const auto at_24_db = static_cast<float>(0.01 * std::pow(10.0, 24.0 / 20.0));
    CHECK(std::fabs(left_at(context.get(), 64, 32) - at_24_db) < 1e-6F);
    REQUIRE(rkau_instance_stop(context.get(), loud, 0.0F) == RKAU_OK);
    REQUIRE(rkau_event_play(context.get(), find_event(context.get(), "soft"), nullptr) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    const auto at_minus_6_db = static_cast<float>(0.01 * std::pow(10.0, -6.0 / 20.0));
    CHECK(std::fabs(left_at(context.get(), 64, 32) - at_minus_6_db) < 1e-6F);
}

TEST_CASE("param pitch curve and random pitch add, and the sum stays at most 24 semitones") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    std::vector<double> ramp(9600);
    for (std::size_t index = 0; index < ramp.size(); ++index) {
        ramp[index] = static_cast<double>(index) / 9600.0;
    }
    host.files.add("ramp.wav",
                   rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32}, ramp));
    host.files.add("events.toml", "[events.up]\nsounds = ['ramp.wav']\npitch_semitones = 20\n"
                                  "params.speed = { range = [0, 1], default = 1 }\n"
                                  "curves = [{ param = 'speed', target = 'pitch_semitones', "
                                  "points = [[0, 0], [1, 12]] }]\n");
    REQUIRE(rkau_event_file_load(context.get(), "events.toml", 11) == RKAU_OK);
    REQUIRE(rkau_event_play(context.get(), find_event(context.get(), "up"), nullptr) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    // 24 semitones: 4 frames of the sound for each output frame.
    const std::vector<float> fast = render(context.get(), 64);
    CHECK(std::fabs(fast[22] - fast[20] - (4.0F / 9600.0F)) < 1e-6F);
}

TEST_CASE("param pitch change of a sound at another rate keeps the rate of the sound") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    // A ramp at 24,000 Hz: each output frame at 48,000 Hz moves half a
    // frame of the sound.
    std::vector<double> ramp(2400);
    for (std::size_t index = 0; index < ramp.size(); ++index) {
        ramp[index] = static_cast<double>(index) / 2400.0;
    }
    host.files.add("ramp.wav",
                   rakit::test::make_wav(
                       WavSpec{.encoding = WavEncoding::float32, .sample_rate = 24000}, ramp));
    host.files.add("events.toml", "[events.siren]\nsounds = ['ramp.wav']\n"
                                  "params.speed = { range = [0, 1] }\n"
                                  "curves = [{ param = 'speed', target = 'pitch_semitones', "
                                  "points = [[0, 0], [1, 12]] }]\n");
    REQUIRE(rkau_event_file_load(context.get(), "events.toml", 11) == RKAU_OK);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), find_event(context.get(), "siren"), &instance) ==
            RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    render(context.get(), 64);
    REQUIRE(rkau_instance_set_param(context.get(), instance, find_param(context.get(), "speed"),
                                    1.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    // +12 semitones: one frame of the sound for each output frame.
    const std::vector<float> after = render(context.get(), 64);
    CHECK(std::fabs(after[12] - after[10] - (1.0F / 2400.0F)) < 1e-6F);
}

TEST_CASE("param value numbers of a name can differ from its place in the values of an event") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    add_step_files(host);
    host.files.add("first.toml", "[events.slide]\nsounds = ['c.wav']\n"
                                 "params.surface = { values = ['mud', 'grass'] }\n");
    REQUIRE(rkau_event_file_load(context.get(), "first.toml", 10) == RKAU_OK);
    // "stone" is the value number 3, but the second value of "step".
    REQUIRE(load_events(context.get(), host,
                        "[events.step]\nsounds = ['c.wav']\n"
                        "params.surface = { values = ['grass', 'stone'] }\n"
                        "sound_sets = { param = 'surface', grass = ['b.wav'], stone = ['a.wav'] "
                        "}\n") == RKAU_OK);
    const rkau_event_id step = find_event(context.get(), "step");
    const rkau_param_id surface = find_param(context.get(), "surface");
    REQUIRE(find_value(context.get(), surface, "stone") == 3);
    CHECK(play_level(context.get(), step) == 0.25F);
    REQUIRE(rkau_event_set_param(context.get(), step, surface, 3.0F) == RKAU_OK);
    CHECK(play_level(context.get(), step) == 0.5F);
    // 1 is "mud", which "step" does not have, and 0 is no value.
    CHECK(rkau_event_set_param(context.get(), step, surface, 1.0F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_event_set_param(context.get(), step, surface, 0.0F) == RKAU_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("param smoothing covers the full range of any size in its time") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load_events(context.get(), host,
                        "[events.engine]\nsounds = ['a.wav']\nloop = true\n"
                        "params.rpm = { range = [1000, 5000], smoothing = 2 }\n"
                        "curves = [{ param = 'rpm', target = 'volume_db', "
                        "points = [[1000, -8], [5000, 0]] }]\n") == RKAU_OK);
    const rkau_instance instance = play(context.get(), find_event(context.get(), "engine"));
    const rkau_param_id rpm = find_param(context.get(), "rpm");
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    REQUIRE(rkau_instance_set_param(context.get(), instance, rpm, 5000.0F) == RKAU_OK);
    // 4000 rpm in 2 seconds: 0.5 seconds move 1000 rpm, 2 dB.
    REQUIRE(rkau_context_update(context.get(), 0.5F) == RKAU_OK);
    CHECK(std::fabs(left_at(context.get(), 480, 400) - level_at_db(-6.0)) < 1e-5F);
    // A move down goes at the same speed.
    REQUIRE(rkau_instance_set_param(context.get(), instance, rpm, 1000.0F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.25F) == RKAU_OK);
    const float down = left_at(context.get(), 480, 400);
    CHECK(std::fabs(down - level_at_db(-7.0)) < 1e-5F);
}

TEST_CASE("param names of a load that runs out of memory are not found after it") {
    const std::string events = "[events.step]\nsounds = ['a.wav']\n"
                               "params.surface = { values = ['stone', 'grass'] }\n"
                               "params.speed = { range = [0, 1] }\n"
                               "sound_sets = { param = 'surface', grass = ['b.wav'] }\n"
                               "curves = [{ param = 'speed', target = 'volume_db', "
                               "points = [[0, -6], [1, 0]] }]\n";
    bool loaded = false;
    for (std::size_t allocations = 0; !loaded && allocations < 400; ++allocations) {
        TestHost host;
        const TestContext context(host);
        REQUIRE(context.ok());
        host.allocator.fail_after(allocations);
        const rkau_result result = load_events(context.get(), host, events);
        host.allocator.fail_after(1000000);
        loaded = result == RKAU_OK;
        rkau_param_id param = 0;
        const rkau_result found = rkau_param_find(context.get(), "surface", 7, &param);
        CHECK(found == (loaded ? RKAU_OK : RKAU_ERROR_NOT_FOUND));
        if (loaded) {
            CHECK(find_value(context.get(), param, "grass") == 2);
            CHECK(play_level(context.get(), find_event(context.get(), "step")) ==
                  level_at_db(-6.0));
        }
    }
    CHECK(loaded);
}

TEST_CASE("param volume curves add their dB, and pitch curves add their semitones") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    std::vector<double> ramp(9600);
    for (std::size_t index = 0; index < ramp.size(); ++index) {
        ramp[index] = static_cast<double>(index) / 9600.0;
    }
    host.files.add("ramp.wav",
                   rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32}, ramp));
    host.files.add("events.toml", "[events.two]\nsounds = ['ramp.wav']\n"
                                  "params.a = { range = [0, 1] }\nparams.b = { range = [0, 1] }\n"
                                  "[[events.two.curves]]\nparam = 'a'\ntarget = 'volume_db'\n"
                                  "points = [[0, -6]]\n"
                                  "[[events.two.curves]]\nparam = 'b'\ntarget = 'volume_db'\n"
                                  "points = [[0, -6]]\n"
                                  "[[events.two.curves]]\nparam = 'a'\ntarget = 'pitch_semitones'\n"
                                  "points = [[0, 5]]\n"
                                  "[[events.two.curves]]\nparam = 'b'\ntarget = 'pitch_semitones'\n"
                                  "points = [[0, 7]]\n");
    REQUIRE(rkau_event_file_load(context.get(), "events.toml", 11) == RKAU_OK);
    REQUIRE(rkau_event_play(context.get(), find_event(context.get(), "two"), nullptr) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    // -12 dB and +12 semitones: each output frame moves 2 frames of the ramp.
    const std::vector<float> samples = render(context.get(), 64);
    const auto gain = static_cast<float>(std::pow(10.0, -12.0 / 20.0));
    CHECK(std::fabs(samples[22] - samples[20] - (gain * 2.0F / 9600.0F)) < 1e-6F);
}

TEST_CASE("param find value gives no value of another parameter with the same name") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    // 64 parameters in one name table: p0 has the values x0 to x31, the
    // others the value v. A search must check the parameter of each name
    // that it meets, also when two names fall in the same slots.
    std::string events;
    for (int event = 0; event < 8; ++event) {
        events += "[events.e" + std::to_string(event) + "]\nsounds = ['a.wav']\n";
        for (int param = 0; param < 8; ++param) {
            const int number = (event * 8) + param;
            events += "params.p" + std::to_string(number) + " = { values = [";
            if (number == 0) {
                for (int index = 0; index < 32; ++index) {
                    events += "'x" + std::to_string(index) + "', ";
                }
            } else {
                events += "'v'";
            }
            events += "] }\n";
        }
    }
    REQUIRE(load_events(context.get(), host, events) == RKAU_OK);
    int found = 0;
    for (int param = 1; param < 64; ++param) {
        const rkau_param_id param_id = find_param(context.get(), "p" + std::to_string(param));
        for (int index = 0; index < 32; ++index) {
            const std::string name = "x" + std::to_string(index);
            std::uint32_t value = 0;
            if (rkau_param_find_value(context.get(), param_id, name.data(), name.size(), &value) !=
                RKAU_ERROR_NOT_FOUND) {
                ++found;
            }
        }
    }
    CHECK(found == 0);
    CHECK(find_value(context.get(), find_param(context.get(), "p0"), "x31") == 32);
}

TEST_CASE("param value numbers after a load that ran out of memory start where they were") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load_events(context.get(), host,
                        "[events.a]\nsounds = ['a.wav']\n"
                        "params.surface = { values = ['stone'] }\n") == RKAU_OK);
    host.files.add("more.toml", "[events.b]\nsounds = ['b.wav']\n"
                                "params.surface = { values = ['grass', 'snow'] }\n");
    rkau_result result = RKAU_ERROR_OUT_OF_MEMORY;
    for (std::size_t allocations = 0; result == RKAU_ERROR_OUT_OF_MEMORY && allocations < 200;
         ++allocations) {
        host.allocator.fail_after(allocations);
        result = rkau_event_file_load(context.get(), "more.toml", 9);
        host.allocator.fail_after(1000000);
    }
    REQUIRE(result == RKAU_OK);
    const rkau_param_id surface = find_param(context.get(), "surface");
    CHECK(find_value(context.get(), surface, "grass") == 2);
    CHECK(find_value(context.get(), surface, "snow") == 3);
}

namespace {

// Plays a looped sine of 0.9 at `tone` Hz through a curve of `target` from
// `low` Hz (x 0) to `high` Hz (x 1) at `rate`, jumps x from 1 to 0 with no
// smoothing, and gives the peak of the second after the jump.
float peak_after_cutoff_jump(std::uint32_t rate, double low, double tone,
                             std::string_view target = "low_pass_hz", double high = 20000.0) {
    TestHost host;
    rkau_context_desc desc = host.context_desc();
    desc.sample_rate = rate;
    const TestContext context(desc);
    std::vector<double> sine(rate);
    for (std::size_t index = 0; index < sine.size(); ++index) {
        sine[index] = 0.9 * std::sin(2.0 * std::numbers::pi * tone * static_cast<double>(index) /
                                     static_cast<double>(rate));
    }
    host.files.add("tone.wav",
                   rakit::test::make_wav(
                       WavSpec{.encoding = WavEncoding::float32, .sample_rate = rate}, sine));
    host.files.add("events.toml", "[events.lp]\nsounds = ['tone.wav']\nloop = true\n"
                                  "params.x = { range = [0, 1], default = 1 }\n"
                                  "curves = [{ param = 'x', target = '" +
                                      std::string(target) + "', points = [[0, " +
                                      std::to_string(low) + "], [1, " + std::to_string(high) +
                                      "]] }]\n");
    rkau_instance instance = 0;
    if (!context.ok() || rkau_event_file_load(context.get(), "events.toml", 11) != RKAU_OK ||
        rkau_event_play(context.get(), find_event(context.get(), "lp"), &instance) != RKAU_OK ||
        rkau_context_update(context.get(), 0.0F) != RKAU_OK) {
        return -1.0F;
    }
    std::vector<float> before(std::size_t{rate} * 2);
    rkau_context_render(context.get(), before.data(), rate / 2);
    rkau_instance_set_param(context.get(), instance, find_param(context.get(), "x"), 0.0F);
    float peak = 0.0F;
    for (int frame = 0; frame < 60; ++frame) {
        rkau_context_update(context.get(), 1.0F / 60.0F);
        peak = std::fmax(peak, peak_of(render(context.get(), rate / 60)));
    }
    return peak;
}

} // namespace

TEST_CASE("param jump of a filter cutoff over many octaves does not ring above the input") {
    // The input peak is 0.9: a filter whose cutoff moves fast must not make
    // the output much louder than its input.
    CHECK(peak_after_cutoff_jump(16000, 10.0, 800.0) < 0.95F);
    CHECK(peak_after_cutoff_jump(8000, 10.0, 400.0) < 0.95F);
    CHECK(peak_after_cutoff_jump(22050, 10.0, 1102.5) < 0.95F);
    CHECK(peak_after_cutoff_jump(48000, 200.0, 1000.0) < 0.95F);
    CHECK(peak_after_cutoff_jump(44100, 100.0, 1000.0) < 0.95F);
}

namespace {

// Plays a looped a.wav (0.5) with a volume curve from -6 dB to 0 dB over the
// range of `param`, sets the top of the range after the start, and gives
// the levels after an update of no time and after one of 1/60 seconds.
std::vector<float> levels_after_set(std::string_view param, float top) {
    TestHost host;
    const TestContext context(host);
    if (!context.ok() || load_events(context.get(), host,
                                     "[events.e]\nsounds = ['a.wav']\nloop = true\nparams.p = " +
                                         std::string(param) +
                                         "\ncurves = [{ param = 'p', target = 'volume_db', "
                                         "points = [[0, -6], [1, 0]] }]\n") != RKAU_OK) {
        return {};
    }
    rkau_instance instance = 0;
    rkau_event_play(context.get(), find_event(context.get(), "e"), &instance);
    rkau_context_update(context.get(), 0.0F);
    render(context.get(), 64);
    rkau_instance_set_param(context.get(), instance, find_param(context.get(), "p"), top);
    rkau_context_update(context.get(), 0.0F);
    const float first = left_at(context.get(), 480, 400);
    rkau_context_update(context.get(), 1.0F / 60.0F);
    return {first, left_at(context.get(), 480, 400)};
}

} // namespace

TEST_CASE("param smoothing so short that its speed is infinite jumps, with no NaN") {
    const std::vector<float> levels =
        levels_after_set("{ range = [0, 1], smoothing = 1e-310 }", 1.0F);
    REQUIRE(levels.size() == 2);
    CHECK(std::fabs(levels[0] - 0.5F) < 1e-5F);
    CHECK(std::fabs(levels[1] - 0.5F) < 1e-5F);
}

TEST_CASE("param smoothing of the widest range in a tiny time moves at the next update") {
    const std::vector<float> levels =
        levels_after_set("{ range = [-3.4e38, 3.4e38], smoothing = 1e-30 }", 1.0F);
    REQUIRE(levels.size() == 2);
    // An update of no time moves no smoothed value.
    CHECK(std::fabs(levels[0] - level_at_db(-6.0)) < 1e-5F);
    CHECK(std::fabs(levels[1] - 0.5F) < 1e-5F);
}

TEST_CASE("param set takes the ends of a range that a float cannot hold exactly") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load_events(context.get(), host,
                        "[events.e]\nsounds = ['a.wav']\nloop = true\n"
                        "params.p = { range = [-0.3, 0.1], default = 0.1 }\n"
                        "curves = [{ param = 'p', target = 'volume_db', "
                        "points = [[-0.3, -6], [0.1, 0]] }]\n") == RKAU_OK);
    const rkau_event_id event = find_event(context.get(), "e");
    const rkau_param_id param = find_param(context.get(), "p");
    CHECK(rkau_event_set_param(context.get(), event, param, 0.1F) == RKAU_OK);
    CHECK(rkau_event_set_param(context.get(), event, param, -0.3F) == RKAU_OK);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), event, &instance) == RKAU_OK);
    CHECK(rkau_instance_set_param(context.get(), instance, param, 0.1F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    CHECK(std::fabs(left_at(context.get(), 64, 32) - level_at_db(0.0)) < 1e-6F);
    // One float step past an end is outside.
    CHECK(rkau_instance_set_param(context.get(), instance, param, std::nextafter(0.1F, 1.0F)) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_event_set_param(context.get(), event, param, std::nextafter(-0.3F, -1.0F)) ==
          RKAU_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("param drop of a high-pass cutoff over many octaves does not thump above the input") {
    CHECK(peak_after_cutoff_jump(48000, 10.0, 400.0, "high_pass_hz") < 0.95F);
    CHECK(peak_after_cutoff_jump(44100, 10.0, 400.0, "high_pass_hz") < 0.95F);
    CHECK(peak_after_cutoff_jump(8000, 10.0, 400.0, "high_pass_hz") < 0.95F);
    CHECK(peak_after_cutoff_jump(48000, 50.0, 300.0, "high_pass_hz", 1000.0) < 0.95F);
    CHECK(peak_after_cutoff_jump(8000, 50.0, 300.0, "high_pass_hz", 1000.0) < 0.95F);
}

TEST_CASE("param set gives invalid argument for an infinite value at the float limit") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load_events(context.get(), host,
                        "[events.e]\nsounds = ['a.wav']\n"
                        "params.p = { range = [-3.4e38, 3.4e38] }\n") == RKAU_OK);
    const rkau_event_id event = find_event(context.get(), "e");
    const rkau_param_id param = find_param(context.get(), "p");
    CHECK(rkau_event_set_param(context.get(), event, param, INFINITY) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_event_set_param(context.get(), event, param, -INFINITY) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_event_set_param(context.get(), event, param, 3.4e38F) == RKAU_OK);
}

TEST_CASE("param curve over the widest range gives finite values") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load_events(context.get(), host,
                        "[events.e]\nsounds = ['a.wav']\nloop = true\n"
                        "params.p = { range = [-3.4e38, 3.4e38], default = 1e38 }\n"
                        "curves = [{ param = 'p', target = 'volume_db', "
                        "points = [[-3.4e38, -6], [3.4e38, 0]] }]\n") == RKAU_OK);
    REQUIRE(rkau_event_play(context.get(), find_event(context.get(), "e"), nullptr) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    const float level = left_at(context.get(), 64, 32);
    CHECK(std::isfinite(level));
    CHECK(level > level_at_db(-6.0));
    CHECK(level < level_at_db(0.0));
}

TEST_CASE("param value number 0 is never a value, so a failed find cannot pick one") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    add_step_files(host);
    REQUIRE(load_events(context.get(), host, step_events) == RKAU_OK);
    const rkau_event_id step = find_event(context.get(), "step");
    const rkau_param_id surface = find_param(context.get(), "surface");
    std::uint32_t value = 99;
    CHECK(rkau_param_find_value(context.get(), surface, "stnoe", 5, &value) ==
          RKAU_ERROR_NOT_FOUND);
    CHECK(value == 0);
    CHECK(rkau_event_set_param(context.get(), step, surface, static_cast<float>(value)) ==
          RKAU_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("param name with names in one event and a range in another fails the load") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    CHECK(load_events(context.get(), host,
                      "[events.named]\nsounds = ['a.wav']\n"
                      "params.surface = { values = ['grass', 'stone'] }\n"
                      "[events.number]\nsounds = ['b.wav']\n"
                      "params.surface = { range = [0, 10] }\n") == RKAU_ERROR_INVALID_FILE);
    CHECK(host.diagnostics.text() ==
          "error events.toml:6:8 the parameter 'surface' has values in another event; one "
          "parameter name has one kind in all event files\n");
    rkau_param_id param = 7;
    CHECK(rkau_param_find(context.get(), "surface", 7, &param) == RKAU_ERROR_NOT_FOUND);
}

TEST_CASE("param name with a range in a later file than its names fails that load only") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load_events(context.get(), host,
                        "[events.named]\nsounds = ['a.wav']\n"
                        "params.surface = { values = ['grass'] }\n") == RKAU_OK);
    host.files.add("more.toml", "[events.number]\nsounds = ['b.wav']\n"
                                "params.speed = { range = [0, 1] }\n"
                                "params.surface = { range = [0, 10] }\n");
    CHECK(rkau_event_file_load(context.get(), "more.toml", 9) == RKAU_ERROR_INVALID_FILE);
    CHECK(host.diagnostics.text() ==
          "error more.toml:4:8 the parameter 'surface' has values in another event; one "
          "parameter name has one kind in all event files\n");
    rkau_param_id param = 7;
    CHECK(rkau_param_find(context.get(), "speed", 5, &param) == RKAU_ERROR_NOT_FOUND);
    CHECK(rkau_param_find(context.get(), "surface", 7, &param) == RKAU_OK);
    host.files.add("number.toml", "[events.number]\nsounds = ['b.wav']\n"
                                  "params.surface = { values = ['grass', 'mud'] }\n");
    CHECK(rkau_event_file_load(context.get(), "number.toml", 11) == RKAU_OK);
}

TEST_CASE("param name with a range in one event and names in another fails the load") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    CHECK(load_events(context.get(), host,
                      "[events.number]\nsounds = ['b.wav']\n"
                      "params.surface = { range = [0, 10] }\n"
                      "[events.named]\nsounds = ['a.wav']\n"
                      "params.surface = { values = ['grass', 'stone'] }\n") ==
          RKAU_ERROR_INVALID_FILE);
    CHECK(host.diagnostics.text() == "error events.toml:6:8 the parameter 'surface' has a range in "
                                     "another event or piece of music; one "
                                     "parameter name has one kind in all event files\n");
}
