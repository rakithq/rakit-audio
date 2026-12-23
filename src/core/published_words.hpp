// The values that the audio thread gives the game thread as one set
// (docs/adr/0005-two-thread-roles-and-lock-free-shared-state.md).
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio {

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

} // namespace rakit::audio
