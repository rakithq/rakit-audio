#pragma once

#include <atomic>
#include <cstdint>
#include <span>
#include <type_traits>

namespace rakit::audio {

// A fixed-size queue of items from one producer thread to one consumer
// thread. It never waits and never allocates
// (docs/adr/0005-two-thread-roles-and-lock-free-shared-state.md).
template <class T> class SpscQueue {
    static_assert(std::is_trivially_copyable_v<T>);

  public:
    // `slots` must have a size that is a power of two, so that the counts can
    // wrap at 2^32 and still name the same slot.
    explicit SpscQueue(std::span<T> slots) noexcept : slots_(slots) {}

    // Producer thread. Gives false when the queue is full.
    bool push(const T& item) noexcept {
        const std::uint32_t written = written_.load(std::memory_order_relaxed);
        const std::uint32_t read = read_.load(std::memory_order_acquire);
        if (written - read == slots_.size()) {
            return false;
        }
        slots_[written & mask()] = item;
        written_.store(written + 1, std::memory_order_release);
        return true;
    }

    // Consumer thread. Gives false when the queue is empty.
    bool pop(T& item) noexcept {
        const std::uint32_t read = read_.load(std::memory_order_relaxed);
        const std::uint32_t written = written_.load(std::memory_order_acquire);
        if (read == written) {
            return false;
        }
        item = slots_[read & mask()];
        read_.store(read + 1, std::memory_order_release);
        return true;
    }

    // The room of the queue.
    [[nodiscard]] std::uint32_t capacity() const noexcept {
        return static_cast<std::uint32_t>(slots_.size());
    }

    // The items in the queue. On the producer thread, the consumer can take
    // items at the same time, so there can be fewer at once; on the consumer
    // thread, there can be more.
    [[nodiscard]] std::uint32_t size() const noexcept {
        return written_.load(std::memory_order_acquire) - read_.load(std::memory_order_acquire);
    }

  private:
    [[nodiscard]] std::uint32_t mask() const noexcept {
        return static_cast<std::uint32_t>(slots_.size() - 1);
    }

    static_assert(std::atomic<std::uint32_t>::is_always_lock_free);

    std::span<T> slots_;
    // The items that the producer wrote and that the consumer read, since
    // the start. Each one wraps at 2^32.
    std::atomic<std::uint32_t> written_{0};
    std::atomic<std::uint32_t> read_{0};
};

} // namespace rakit::audio
