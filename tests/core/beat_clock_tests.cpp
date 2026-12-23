// Tests of the beat clock module over a long time: the render calls and the
// timeline of the music in, the beat out.
#include "core/beat_clock.hpp"
#include "core/music_timeline.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

using rakit::audio::BeatClock;
using rakit::audio::HeardBeat;
using rakit::audio::MusicTimeline;
using rakit::audio::SectionStart;

namespace {

constexpr double nanoseconds = 1e9;
constexpr double rate = 48000.0;
// A pass of 2 bars has 176400 frames at 110.25 beats per minute, so no beat is
// a whole number of milliseconds.
constexpr double beat_seconds = 60.0 / 110.25;

// A piece of music that a device plays: a clock of its own, and the render
// calls at the times that the test gives.
class Device {
  public:
    Device()
        : clock_(
              rkau_clock{
                  .user_data = &now_,
                  .now =
                      [](void* user_data) { return *static_cast<const std::uint64_t*>(user_data); },
              },
              48000) {
        timeline_.wait_for(SectionStart{
            .group = 1,
            .section = 5,
            .step = (std::uint64_t{44100} << 32U) / 48000,
            .sample_rate = 44100,
            .bars = 2,
            .beats_per_bar = 4,
            .bpm = 110.25,
        });
        static_cast<void>(timeline_.change(false));
    }

    // The host asks for `frames` frames at `seconds`, and the render needs
    // `render_seconds` for them.
    void call(double seconds, std::uint32_t frames, double render_seconds = 0.0) {
        now_ = to_time(seconds);
        clock_.start_call(frames);
        clock_.play(timeline_, frames, frames);
        timeline_.advance(frames);
        now_ = to_time(seconds + render_seconds);
        clock_.finish_call(0);
    }

    // How far the beat at `seconds`, with an output delay of `delay` seconds,
    // is from the one of the output frame at `expected` seconds of the music.
    [[nodiscard]] double error(double seconds, double delay, double expected) const {
        const HeardBeat heard = clock_.beat_at(to_time(seconds), delay);
        const double difference = heard.seconds_from_beat - expected;
        // Half a beat after a beat is half a beat before the next one.
        return std::abs(difference - (std::round(difference / beat_seconds) * beat_seconds));
    }

  private:
    // The clock starts at one hour.
    static std::uint64_t to_time(double seconds) {
        return static_cast<std::uint64_t>(std::llround((3600.0 + seconds) * nanoseconds));
    }

    std::uint64_t now_ = 0;
    BeatClock clock_;
    MusicTimeline timeline_;
};

// From -0.01 to 0.01.
double next_jitter(std::uint32_t& random) {
    random = (random * 1664525U) + 1013904223U;
    return ((static_cast<double>(random >> 16U) / 65535.0) - 0.5) * 0.02;
}

} // namespace

TEST_CASE("the beat stays right for one hour, with calls that come early or late") {
    for (const std::uint32_t frames : {480U, 1024U, 4096U}) {
        Device device;
        const double call_seconds = frames / rate;
        std::uint32_t random = 12345;
        double last = -1.0;
        double most = 0.0;
        for (int call = 0; call * call_seconds < 3600.0; ++call) {
            const double time = call * call_seconds;
            last = std::max(time + next_jitter(random), last);
            device.call(last, frames);
            if (time > 2.0) {
                most = std::max(most, device.error(time, 0.05, time - 0.05));
            }
        }
        CHECK(most < 0.003);
    }
}

// The device takes 2048 frames in calls of 512, one right after the other. Each
// render needs 40% of the time that its frames play.
TEST_CASE("the beat is right when a device with a slow render takes its frames in some calls") {
    Device device;
    double most = 0.0;
    for (int buffer = 0; buffer < 300; ++buffer) {
        const double time = buffer * (2048.0 / rate);
        for (int part = 0; part < 4; ++part) {
            const double render_seconds = 0.4 * 512.0 / rate;
            device.call(time + (part * render_seconds), 512, render_seconds);
        }
        if (buffer > 0) {
            most = std::max(most, device.error(time + 0.03, 0.05, time - 0.02));
        }
    }
    CHECK(most < 0.0001);
}

TEST_CASE("the beat is right again soon after a short break of the device") {
    for (const double pause : {0.02, 0.045, -0.03}) {
        Device device;
        for (int call = 0; call < 400; ++call) {
            device.call(call * 0.01, 480);
        }
        // The device plays all frames from here on later, or takes some of them
        // at once and then plays earlier.
        for (int call = 400; call < 464; ++call) {
            device.call(std::max((call * 0.01) + pause, 3.99), 480);
        }
        CHECK(device.error(4.63 + pause, 0.05, 4.58) < 0.001);
    }
}

TEST_CASE("the frames from before a break of the device keep their beat") {
    for (const double pause : {0.045, 0.1, 0.5}) {
        Device device;
        for (int call = 0; call < 400; ++call) {
            device.call(call * 0.01, 480);
        }
        for (int call = 400; call < 464; ++call) {
            device.call((call * 0.01) + pause, 480);
        }
        // With a delay of 0.9 seconds, the player still hears them.
        CHECK(device.error(4.6, 0.9, 3.7) < 0.001);
        // In the break, the music waits.
        CHECK(device.error(4.0 + (pause / 2.0), 0.0, 4.0) < 0.001);
        CHECK(device.error(4.2 + pause, 0.0, 4.2) < 0.001);
    }
}
