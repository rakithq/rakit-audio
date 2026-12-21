// Tests of plays that start in the middle of a sound, and of the play
// position, through the C API.
#include "byte_decoder.hpp"
#include "golden_audio.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "range_context.hpp"
#include "wav_bytes.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::byte_file;
using rakit::test::ByteDecoder;
using rakit::test::max_difference;
using rakit::test::MixContext;
using rakit::test::played_part;
using rakit::test::ramp_at;
using rakit::test::ramp_wav;
using rakit::test::RangeContext;

namespace {

constexpr double rate = 48000.0;
constexpr float tolerance = 1e-6F;

rkau_instance play_at(const MixContext& mix, std::string_view name, double seconds) {
    rkau_event_id event = 0;
    rkau_event_find(mix.get(), name.data(), name.size(), &event);
    rkau_instance instance = 0;
    CHECK(rkau_event_play_at(mix.get(), event, seconds, &instance) == RKAU_OK);
    return instance;
}

double position_of(const MixContext& mix, rkau_instance instance) {
    double seconds = -1.0;
    CHECK(rkau_instance_get_play_position(mix.get(), instance, &seconds) == RKAU_OK);
    return seconds;
}

// Plays the 48 kHz file `bytes` from each of `starts` in the load mode `mode`
// and compares the sound with the same part of the decoded file.
void check_starts(const std::string& name, const std::string& bytes, std::string_view mode,
                  const std::vector<std::size_t>& starts, std::size_t file_frames) {
    rakit::test::check_starts(RangeContext(name, bytes, "load = '" + std::string(mode) + "'"),
                              starts, file_frames);
}

} // namespace

TEST_CASE("start position: a decoded sound starts at the frame with a fade in of 5 ms") {
    MixContext mix;
    REQUIRE(mix.load_events("[events.ramp]\nsounds = ['ramp.wav']\nload = 'decoded'\n") == RKAU_OK);
    play_at(mix, "ramp", 0.5);
    mix.update();
    const std::vector<float> left = mix.render_left(1000);
    std::vector<float> wanted;
    for (std::size_t frame = 0; frame < left.size(); ++frame) {
        const float fade = frame < 240 ? static_cast<float>(frame + 1) / 240.0F : 1.0F;
        wanted.push_back(ramp_at(24000 + frame) * fade);
    }
    CHECK(rakit::test::count_differences(left, wanted, tolerance) == 0);
}

TEST_CASE("start position: position 0 is the same as a play") {
    MixContext mix;
    REQUIRE(mix.load_events("[events.ramp]\nsounds = ['ramp.wav']\n") == RKAU_OK);
    play_at(mix, "ramp", 0.0);
    mix.update();
    const std::vector<float> left = mix.render_left(300);
    CHECK(left[0] == ramp_at(0));
    CHECK(left[299] == ramp_at(299));
}

TEST_CASE("start position: a longer fade in of the event takes the place of the short one") {
    MixContext mix;
    REQUIRE(mix.load_events("[events.ramp]\nsounds = ['ramp.wav']\nfade_in = 0.01\n") == RKAU_OK);
    play_at(mix, "ramp", 0.5);
    mix.update();
    const std::vector<float> left = mix.render_left(500);
    CHECK(std::abs(left[239] - (ramp_at(24239) * 0.5F)) < tolerance);
    CHECK(std::abs(left[480] - ramp_at(24480)) < tolerance);
}

TEST_CASE("start position: each load mode of a WAV file starts at the exact frame") {
    const std::vector<std::size_t> starts{1, 2, 255, 24000, 47999};
    for (const std::string_view mode : {"decoded", "compressed"}) {
        check_starts("ramp.wav", ramp_wav(48000), mode, starts, 48000);
    }
}

TEST_CASE("start position: each load mode of an IMA ADPCM file starts at the exact frame") {
    const std::string bytes = rakit::test::golden_bytes("input_adpcm_loop_stereo.wav");
    for (const std::string_view mode : {"decoded", "compressed"}) {
        check_starts("line.wav", bytes, mode, {1, 1000, 1017, 5999}, 6000);
    }
}

TEST_CASE("start position: a file of a decoder plug-in starts at the exact frame") {
    ByteDecoder decoder;
    decoder.unit = 64;
    decoder.priming = 100;
    for (const std::string_view mode : {"decoded", "compressed"}) {
        RangeContext range(
            "sound.tst", byte_file(9700), "load = '" + std::string(mode) + "'",
            [](rkau_context_desc&) {},
            [&decoder](rkau_context* context) { decoder.add_to(context); });
        REQUIRE(range.ok());
        const std::vector<float> whole = range.whole(9600);
        for (const std::size_t start : {std::size_t{1}, std::size_t{28}, std::size_t{5000}}) {
            range.play_at(static_cast<double>(start) / rate);
            const std::size_t frames = 9600 - start + 512;
            CHECK(max_difference(range.render(frames), played_part(whole, start, frames)) <
                  tolerance);
        }
    }
}

TEST_CASE("start position: a position rounds to the nearest frame of the file") {
    MixContext mix;
    mix.host.files.add("slow.wav", rakit::test::make_wav(
                                       rakit::test::WavSpec{
                                           .encoding = rakit::test::WavEncoding::float32,
                                           .sample_rate = 44100,
                                       },
                                       std::vector<double>(44100, 0.25)));
    REQUIRE(mix.load_events("[events.slow]\nsounds = ['slow.wav']\n") == RKAU_OK);
    // A sound that did not render yet is at its start position.
    for (const std::uint32_t frame : {1U, 3U, 12345U, 44099U}) {
        const rkau_instance instance = play_at(mix, "slow", frame / 44100.0);
        mix.update();
        CHECK(position_of(mix, instance) == frame / 44100.0);
        rkau_instance_stop(mix.get(), instance, 0.0F);
        const rkau_instance near = play_at(mix, "slow", (frame + 0.4) / 44100.0);
        mix.update();
        CHECK(position_of(mix, near) == frame / 44100.0);
        rkau_instance_stop(mix.get(), near, 0.0F);
        mix.update();
        mix.skip(256);
        mix.update();
    }
}

TEST_CASE("start position: a position after the end ends a sound with no loop") {
    for (const std::string_view mode : {"decoded", "compressed"}) {
        RangeContext range("ramp.wav", ramp_wav(4800), "load = '" + std::string(mode) + "'");
        REQUIRE(range.ok());
        for (const double seconds : {0.1, 0.2, 1e300}) {
            const rkau_instance instance = range.play_at(seconds);
            CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
            CHECK(rakit::test::peak(range.render(256)) == 0.0F);
        }
    }
}

TEST_CASE("start position: a position after the end goes on inside a loop") {
    for (const std::string_view mode : {"decoded", "compressed"}) {
        RangeContext range("ramp.wav", ramp_wav(4800),
                           "loop = true\nload = '" + std::string(mode) + "'");
        REQUIRE(range.ok());
        const std::vector<float> whole = range.whole(4800);
        // Two whole passes and 1000 frames.
        range.play_at(10600.0 / rate);
        CHECK(max_difference(range.render(9600),
                             played_part(whole, 1000, 9600, {.start = 0, .end = 4800})) <
              tolerance);
    }
}

TEST_CASE("start position: bad positions and calls give an error and play nothing") {
    MixContext mix;
    REQUIRE(mix.load_events("[events.ramp]\nsounds = ['ramp.wav']\n") == RKAU_OK);
    rkau_event_id event = 0;
    REQUIRE(rkau_event_find(mix.get(), "ramp", 4, &event) == RKAU_OK);
    constexpr double infinity = std::numeric_limits<double>::infinity();
    const std::array<double, 4> positions{
        -0.001,
        infinity,
        -infinity,
        std::numeric_limits<double>::quiet_NaN(),
    };
    for (const double seconds : positions) {
        rkau_instance instance = 7;
        CHECK(rkau_event_play_at(mix.get(), event, seconds, &instance) ==
              RKAU_ERROR_INVALID_ARGUMENT);
        CHECK(instance == 0);
    }
    CHECK(rkau_event_play_at(nullptr, event, 0.0, nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_event_play_at(mix.get(), 99, 0.0, nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_event_play_at(mix.get(), event, 0.5, nullptr) == RKAU_OK);
    mix.update();
    CHECK(rakit::test::peak(mix.render(256)) > 0.0F);
}

TEST_CASE("play position: it moves on with the sound, stands in a pause and goes back in a loop") {
    MixContext mix;
    REQUIRE(mix.load_events("[events.ramp]\nsounds = ['ramp.wav']\nloop = true\n") == RKAU_OK);
    const rkau_instance instance = play_at(mix, "ramp", 0.25);
    // Before its start, it has the position of the play.
    CHECK(position_of(mix, instance) == 0.25);
    mix.update();
    CHECK(position_of(mix, instance) == 0.25);
    mix.skip(4800);
    CHECK(std::abs(position_of(mix, instance) - 0.35) < 1e-9);
    REQUIRE(rkau_instance_set_paused(mix.get(), instance, 1) == RKAU_OK);
    mix.update();
    mix.skip(480);
    const double paused = position_of(mix, instance);
    mix.skip(4800);
    CHECK(position_of(mix, instance) == paused);
    REQUIRE(rkau_instance_set_paused(mix.get(), instance, 0) == RKAU_OK);
    mix.update();
    mix.skip(33600);
    CHECK(position_of(mix, instance) < 0.25);
}

TEST_CASE("play position: a virtual instance moves on too") {
    MixContext mix;
    REQUIRE(mix.load_events("[events.ramp]\nsounds = ['ramp.wav']\n") == RKAU_OK);
    REQUIRE(mix.load_mix("[buses.quiet]\nvolume_db = -96.0\n") == RKAU_OK);
    REQUIRE(rkau_bus_set_volume(mix.get(), mix.bus("master"), 0.0F) == RKAU_OK);
    mix.update();
    const rkau_instance instance = play_at(mix, "ramp", 0.5);
    mix.update();
    mix.skip(4800);
    mix.update();
    rkau_instance_state state = RKAU_INSTANCE_STATE_ENDED;
    REQUIRE(rkau_instance_get_state(mix.get(), instance, &state) == RKAU_OK);
    CHECK(state == RKAU_INSTANCE_STATE_VIRTUAL);
    CHECK(std::abs(position_of(mix, instance) - 0.6) < 1e-9);
}

TEST_CASE("play position: errors") {
    MixContext mix;
    REQUIRE(mix.load_events("[events.ramp]\nsounds = ['ramp.wav']\n") == RKAU_OK);
    const rkau_instance instance = play_at(mix, "ramp", 0.5);
    double seconds = 7.0;
    CHECK(rkau_instance_get_play_position(mix.get(), instance, nullptr) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_instance_get_play_position(nullptr, instance, &seconds) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(seconds == 0.0);
    seconds = 7.0;
    CHECK(rkau_instance_get_play_position(mix.get(), 0, &seconds) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(seconds == 0.0);
    REQUIRE(rkau_instance_stop(mix.get(), instance, 0.0F) == RKAU_OK);
    mix.update();
    mix.skip(256);
    mix.update();
    seconds = 7.0;
    CHECK(rkau_instance_get_play_position(mix.get(), instance, &seconds) ==
          RKAU_ERROR_STALE_HANDLE);
    CHECK(seconds == 0.0);
}
