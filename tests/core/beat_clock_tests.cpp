// Tests of the beat clock module over a long time: the render calls and the
// timeline of the music in, the beat out.
#include "core/beat_clock.hpp"
#include "core/music_timeline.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "random.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>

using rakit::audio::BeatClock;
using rakit::audio::HeardBeat;
using rakit::audio::MusicTimeline;
using rakit::audio::SectionStart;
using rakit::test::next_random;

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
            last = std::max(time + (0.01 * next_random(random)), last);
            device.call(last, frames);
            if (time > 2.0) {
                most = std::max(most, device.error(time, 0.05, time - 0.05));
            }
        }
        CHECK(most < 0.003);
    }
}

// The times of some hosts are early and late in slow waves, for example when
// their timer has other steps than the device.
TEST_CASE("the beat stays right when the calls come early or late in slow waves") {
    for (const std::uint32_t frames : {480U, 1024U, 2048U}) {
        for (const double wave_seconds : {1.0, 2.0}) {
            Device device;
            const double call_seconds = frames / rate;
            double last = -1.0;
            double most = 0.0;
            for (int call = 0; call * call_seconds < 120.0; ++call) {
                const double time = call * call_seconds;
                const double late = 0.01 * std::sin(2.0 * std::numbers::pi * time / wave_seconds);
                last = std::max(time + late, last);
                device.call(last, frames);
                if (time > 10.0) {
                    most = std::max(most, device.error(time, 0.05, time - 0.05));
                }
            }
            CHECK(most < 0.003);
        }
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
    for (const double jitter : {0.0, 0.005, 0.01}) {
        for (const double pause : {0.01, 0.015, 0.02, 0.045, 0.06, -0.03}) {
            // A small break in a large jitter needs more time.
            if (pause * 1.5 < jitter) {
                continue;
            }
            Device device;
            std::uint32_t random = 12345;
            // The device plays all frames from the call 400 on later, or takes
            // some of them at once and then plays earlier.
            double last = -1.0;
            for (int call = 0; call < 500; ++call) {
                const double late = (jitter * next_random(random)) + (call < 400 ? 0.0 : pause);
                last = std::max((call * 0.01) + late, last);
                device.call(last, 480);
            }
            CHECK(device.error(4.99 + pause, 0.05, 4.94) < 0.001 + (jitter * 0.2));
        }
    }
}

TEST_CASE("a break of the device does not hide the next one") {
    for (const double first : {0.03, 1.0, 10.0}) {
        for (const double second : {0.02, 0.045, 0.1}) {
            Device device;
            double pause = 0.0;
            for (int call = 0; call < 250; ++call) {
                if (call == 100) {
                    pause += first;
                } else if (call == 200) {
                    pause += second;
                }
                device.call((call * 0.01) + pause, 480);
            }
            CHECK(device.error(2.49 + pause, 0.05, 2.44) < 0.001);
        }
    }
}

// The device can also take its frames sooner than before: the opposite of a break.
TEST_CASE("a break of the device is found also after the device got faster again") {
    for (const double last : {0.02, 0.04}) {
        Device device;
        double pause = 0.0;
        for (int call = 0; call < 1450; ++call) {
            if (call == 100) {
                pause += 0.02;
            } else if (call == 800) {
                pause -= 0.02;
            } else if (call == 1400) {
                pause += last;
            }
            device.call((call * 0.01) + pause, 480);
        }
        CHECK(device.error(14.49 + pause, 0.05, 14.44) < 0.001);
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

// The device has enough frames for the time of the late call, so the sound has
// no break.
TEST_CASE("one late call does not move the beat") {
    for (const double late : {0.02, 0.055, 0.2}) {
        Device device;
        double most = 0.0;
        for (int call = 0; call < 500; ++call) {
            const double time = call * 0.01;
            // The calls after it come at once, until they are on time again.
            device.call(call >= 400 ? std::max(time, 4.0 + late) : time, 480);
            if (call > 10) {
                most = std::max(most, device.error(time, 0.05, time - 0.05));
            }
        }
        CHECK(most < 0.002);
    }
}

// The device needs a little time between the calls after the late one.
TEST_CASE("the beat stays while a device makes a late call good") {
    for (const double late : {0.1, 0.3}) {
        for (const double catch_up_seconds : {0.0004, 0.0025, 0.005}) {
            Device device;
            double time = 0.0;
            double most = 0.0;
            for (int call = 0; call < 600; ++call) {
                time = std::max(call * 0.01, time + catch_up_seconds);
                if (call == 400) {
                    time += late;
                }
                device.call(time, 480);
                if (call > 50) {
                    most = std::max(most, device.error(time, 0.4, time - 0.4));
                }
            }
            CHECK(most < 0.003);
        }
    }
}

// Each render needs more time than its frames play, so all sound comes later and
// later.
TEST_CASE("the beat stays near the sound when the render is too slow") {
    for (const double render_seconds : {0.0105, 0.012, 0.015}) {
        Device device;
        double most = 0.0;
        double most_after = 0.0;
        double time = 0.0;
        for (int call = 0; call < 800; ++call) {
            const bool is_slow = call >= 200 && call < 600;
            device.call(time, 480, is_slow ? render_seconds : 0.001);
            if (call > 10) {
                const double error = device.error(time, 0.05, (call * 0.01) - 0.05);
                most = std::max(most, error);
                most_after = std::max(most_after, call >= 650 ? error : 0.0);
            }
            time += is_slow ? render_seconds : 0.01;
        }
        CHECK(most < 0.06);
        CHECK(most_after < 0.002);
    }
}

TEST_CASE("the beat follows a device whose clock is a little slow or fast") {
    for (const double drift : {-0.0003, 0.0003}) {
        Device device;
        double most = 0.0;
        for (int call = 0; call < 60000; ++call) {
            const double time = call * 0.01 * (1.0 + drift);
            device.call(time, 480);
            if (call > 10) {
                most = std::max(most, device.error(time, 0.05, (call * 0.01) - 0.05));
            }
        }
        CHECK(most < 0.002);
    }
}
