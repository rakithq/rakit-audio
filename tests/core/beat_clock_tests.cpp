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

TEST_CASE("the beat stays right for one hour, with calls that come early or late") {
    std::uint64_t now = 0;
    BeatClock clock(
        rkau_clock{
            .user_data = &now,
            .now = [](void* user_data) { return *static_cast<const std::uint64_t*>(user_data); },
        },
        48000);
    MusicTimeline timeline;
    // A pass of 2 bars has 176400 frames at 110.25 beats per minute, so no beat
    // is a whole number of milliseconds.
    constexpr double beat_seconds = 60.0 / 110.25;
    timeline.wait_for(SectionStart{
        .group = 1,
        .section = 5,
        .step = (std::uint64_t{44100} << 32U) / 48000,
        .sample_rate = 44100,
        .bars = 2,
        .beats_per_bar = 4,
        .bpm = 110.25,
    });
    static_cast<void>(timeline.change(false));

    std::uint32_t random = 12345;
    std::uint64_t last = 0;
    double most = 0.0;
    constexpr std::uint32_t frames = 480;
    constexpr std::uint64_t call_time = 10'000'000;
    constexpr std::uint64_t calls = 360'000;
    for (std::uint64_t call = 1; call <= calls; ++call) {
        // From 0 to 20 ms late, which is 10 ms early or late for the average.
        random = (random * 1664525U) + 1013904223U;
        const std::uint64_t late = (std::uint64_t{random >> 16U} * 20'000'000) / 65535;
        now = std::max((call * call_time) + late, last);
        last = now;
        clock.start_call(frames);
        clock.play(timeline, frames, frames);
        timeline.advance(frames);
        clock.finish_call(0);

        if (call > 200) {
            const HeardBeat heard = clock.beat_at((call + 1) * call_time, 0.01);
            // The frame that is heard then: 10 ms for the delay, 10 ms for the
            // average of the calls, and the first call comes at 10 ms.
            const double beats = static_cast<double>(call - 2) * 0.01 / beat_seconds;
            const double expected = (beats - std::round(beats)) * beat_seconds;
            const double error = std::abs(heard.seconds_from_beat - expected);
            // Half a beat after a beat is half a beat before the next one.
            most = std::max(most, std::min(error, std::abs(beat_seconds - error)));
        }
    }
    CHECK(most < 0.003);
}
