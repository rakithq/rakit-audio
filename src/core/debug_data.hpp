// The debug data that the audio thread collects and the game thread reads
// (docs/adr/0019-debug-data.md).
#pragma once

#include "rakit_audio_debug.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>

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

// A block of 64-bit words that one thread writes and another thread reads,
// with no lock: a sequence lock. The writer never waits. The reader tries
// again when a write was in progress. After a few tries it gives the words
// of its last read, from memory of its own.
class PublishedWords {
  public:
    // `last_read` has the size of `words`, and only the reader uses it.
    PublishedWords(std::span<std::atomic<std::uint64_t>> words,
                   std::span<std::uint64_t> last_read) noexcept
        : words_(words), last_read_(last_read) {}

    // Writer thread: starts a write. Readers do not take the words until
    // end_write().
    void begin_write() noexcept {
        sequence_.store(sequence_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
    }
    void write(std::size_t index, std::uint64_t value) noexcept {
        words_[index].store(value, std::memory_order_relaxed);
    }
    // Writer thread: ends the write that begin_write() started.
    void end_write() noexcept {
        sequence_.store(sequence_.load(std::memory_order_relaxed) + 1, std::memory_order_release);
    }

    // Reader thread: copies the words from `first` to `out`, all from one
    // write. When a write was in progress at each try, gives the words of
    // the last read of the same words (zeros before the first read).
    void read(std::size_t first, std::span<std::uint64_t> out) const noexcept {
        const std::span<std::uint64_t> last = last_read_.subspan(first, out.size());
        for (int attempt = 0; attempt < read_attempts; ++attempt) {
            const std::uint32_t before = sequence_.load(std::memory_order_acquire);
            if ((before & 1U) != 0) {
                continue;
            }
            for (std::size_t index = 0; index < out.size(); ++index) {
                out[index] = words_[first + index].load(std::memory_order_relaxed);
            }
            std::atomic_thread_fence(std::memory_order_acquire);
            if (sequence_.load(std::memory_order_relaxed) == before) {
                std::ranges::copy(out, last.begin());
                return;
            }
        }
        std::ranges::copy(last, out.begin());
    }

  private:
    static constexpr int read_attempts = 64;
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free);

    std::span<std::atomic<std::uint64_t>> words_;
    std::span<std::uint64_t> last_read_;
    // Odd while a write is in progress.
    std::atomic<std::uint32_t> sequence_{0};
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
