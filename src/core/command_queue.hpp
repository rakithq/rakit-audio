#pragma once

#include "codec/wav.hpp"

#include <atomic>
#include <cstdint>
#include <span>

namespace rakit::audio {

enum class CommandType : std::uint8_t {
    // Start `sound` on `voice`.
    start,
    // Fade `voice` out over `fade_frames` frames, then stop it.
    stop,
};

// A change from the game thread for the mixer on the audio thread.
struct Command {
    CommandType type = CommandType::start;
    std::uint32_t voice = 0;
    const codec::DecodedSound* sound = nullptr;
    std::uint32_t fade_frames = 0;
};

// A fixed-size queue of commands from one producer (the game thread) to one
// consumer (the audio thread). It never waits and never allocates
// (docs/adr/0005-two-thread-roles-and-lock-free-shared-state.md).
class CommandQueue {
  public:
    // `slots` must have a size that is a power of two, so that the counts can
    // wrap at 2^32 and still name the same slot.
    explicit CommandQueue(std::span<Command> slots) noexcept : slots_(slots) {}

    // Game thread. Gives false when the queue is full.
    bool push(const Command& command) noexcept {
        const std::uint32_t written = written_.load(std::memory_order_relaxed);
        const std::uint32_t read = read_.load(std::memory_order_acquire);
        if (written - read == slots_.size()) {
            return false;
        }
        slots_[written & mask()] = command;
        written_.store(written + 1, std::memory_order_release);
        return true;
    }

    // Audio thread. Gives false when the queue is empty.
    bool pop(Command& command) noexcept {
        const std::uint32_t read = read_.load(std::memory_order_relaxed);
        const std::uint32_t written = written_.load(std::memory_order_acquire);
        if (read == written) {
            return false;
        }
        command = slots_[read & mask()];
        read_.store(read + 1, std::memory_order_release);
        return true;
    }

  private:
    [[nodiscard]] std::uint32_t mask() const noexcept {
        return static_cast<std::uint32_t>(slots_.size() - 1);
    }

    static_assert(std::atomic<std::uint32_t>::is_always_lock_free);

    std::span<Command> slots_;
    // The commands that the game thread wrote and that the audio thread read,
    // since the start. Each one wraps at 2^32.
    std::atomic<std::uint32_t> written_{0};
    std::atomic<std::uint32_t> read_{0};
};

} // namespace rakit::audio
