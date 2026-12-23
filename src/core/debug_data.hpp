// The debug data that the audio thread collects and the game thread reads
// (docs/adr/0019-debug-data.md).
#pragma once

#include "core/published_words.hpp"
#include "rakit_audio_debug.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace rakit::audio {

constexpr double nanoseconds_per_second = 1e9;
constexpr double nanoseconds_per_microsecond = 1e3;

// The frames of a window of the debug data at `sample_rate`: 100 ms,
// rounded up.
[[nodiscard]] constexpr std::uint32_t debug_window_frames(std::uint32_t sample_rate) noexcept {
    constexpr std::uint32_t window_divider = 1000U / RKAU_DEBUG_WINDOW_MILLISECONDS;
    return (sample_rate + window_divider - 1) / window_divider;
}

class BusMeter;

// The settings of the debug data on the audio thread, from
// rkau_debug_enable.
struct DebugSettings {
    rkau_debug_flags flags = 0;
    rkau_debug_clock clock{};
    // The meter of the bus levels, with RKAU_DEBUG_BUS_LEVELS.
    BusMeter* meter = nullptr;
};

// The times of the render calls, for rkau_debug_get_render_times.
struct RenderTimes {
    std::uint32_t last_frames = 0;
    std::uint64_t last_nanoseconds = 0;
    // The last complete window.
    std::uint32_t window_calls = 0;
    std::uint64_t window_nanoseconds = 0;
    std::uint64_t window_frames = 0;
    std::uint64_t max_nanoseconds = 0;
    // The largest time of one call divided by the time of its frames.
    double max_load = 0.0;
};

// Measures the render calls with the clock of the host. The audio thread
// calls start() and finish() around each render call; the game thread calls
// times().
class RenderTimer {
  public:
    // `window_frames` is the length of a window, 1 or more.
    RenderTimer(std::uint32_t sample_rate, std::uint32_t window_frames) noexcept
        : sample_rate_(sample_rate), window_frames_(window_frames), published_(words_, last_read_) {
    }
    ~RenderTimer() = default;
    // The published words point to a member.
    RenderTimer(const RenderTimer&) = delete;
    RenderTimer& operator=(const RenderTimer&) = delete;
    RenderTimer(RenderTimer&&) = delete;
    RenderTimer& operator=(RenderTimer&&) = delete;

    // Audio thread, in a render call: uses `settings` from now on. A new
    // clock starts a new window, and measures the render call from now on.
    void set(const DebugSettings& settings) noexcept {
        const bool times_on = (settings.flags & RKAU_DEBUG_RENDER_TIMES) != 0;
        const bool new_clock = times_on && (!on_ || settings.clock.now != clock_.now ||
                                            settings.clock.user_data != clock_.user_data);
        on_ = times_on;
        clock_ = settings.clock;
        if (new_clock) {
            window_ = Window();
            started_ = true;
            start_time_ = clock_.now(clock_.user_data);
        }
    }

    // Audio thread: the start of a render call. Reads the clock when the
    // render times are on.
    void start() noexcept {
        started_ = on_;
        if (started_) {
            start_time_ = clock_.now(clock_.user_data);
        }
    }

    // Audio thread: the end of a render call of `frames` frames that
    // start() measured.
    void finish(std::uint32_t frames) noexcept {
        if (!started_ || !on_ || frames == 0) {
            return;
        }
        const std::uint64_t end = clock_.now(clock_.user_data);
        const std::uint64_t time = end > start_time_ ? end - start_time_ : 0;
        ++window_.calls;
        window_.nanoseconds += time;
        window_.frames += frames;
        window_.max_nanoseconds = std::max(window_.max_nanoseconds, time);
        window_.max_load = std::max(window_.max_load, load(time, frames));
        const bool complete = window_.frames >= window_frames_;
        published_.begin_write();
        published_.write(Word::last_frames, frames);
        published_.write(Word::last_nanoseconds, time);
        if (complete) {
            published_.write(Word::window_calls, window_.calls);
            published_.write(Word::window_nanoseconds, window_.nanoseconds);
            published_.write(Word::window_frames, window_.frames);
            published_.write(Word::max_nanoseconds, window_.max_nanoseconds);
            published_.write(Word::max_load, std::bit_cast<std::uint64_t>(window_.max_load));
            window_ = Window();
        }
        published_.end_write();
    }

    // Game thread: the times of the last call and the last complete window.
    [[nodiscard]] RenderTimes times() const noexcept {
        std::array<std::uint64_t, word_count> words{};
        published_.read(0, words);
        return RenderTimes{
            .last_frames = static_cast<std::uint32_t>(words[Word::last_frames]),
            .last_nanoseconds = words[Word::last_nanoseconds],
            .window_calls = static_cast<std::uint32_t>(words[Word::window_calls]),
            .window_nanoseconds = words[Word::window_nanoseconds],
            .window_frames = words[Word::window_frames],
            .max_nanoseconds = words[Word::max_nanoseconds],
            .max_load = std::bit_cast<double>(words[Word::max_load]),
        };
    }

  private:
    // The places of the values in the published words.
    struct Word {
        static constexpr std::size_t last_frames = 0;
        static constexpr std::size_t last_nanoseconds = 1;
        static constexpr std::size_t window_calls = 2;
        static constexpr std::size_t window_nanoseconds = 3;
        static constexpr std::size_t window_frames = 4;
        static constexpr std::size_t max_nanoseconds = 5;
        static constexpr std::size_t max_load = 6;
    };
    static constexpr std::size_t word_count = 7;

    struct Window {
        std::uint32_t calls = 0;
        std::uint64_t nanoseconds = 0;
        std::uint64_t frames = 0;
        std::uint64_t max_nanoseconds = 0;
        double max_load = 0.0;
    };

    // The time `nanoseconds` divided by the time of `frames` frames.
    [[nodiscard]] double load(std::uint64_t nanoseconds, std::uint32_t frames) const noexcept {
        return static_cast<double>(nanoseconds) * static_cast<double>(sample_rate_) /
               (static_cast<double>(frames) * nanoseconds_per_second);
    }

    std::uint32_t sample_rate_;
    std::uint64_t window_frames_;
    bool on_ = false;
    bool started_ = false;
    rkau_debug_clock clock_{};
    std::uint64_t start_time_ = 0;
    Window window_;
    std::array<std::atomic<std::uint64_t>, word_count> words_{};
    // Game thread.
    std::array<std::uint64_t, word_count> last_read_{};
    PublishedWords published_;
};

} // namespace rakit::audio
