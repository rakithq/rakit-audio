#pragma once

#include "core/voice_source.hpp"

#include <atomic>
#include <cstdint>
#include <span>

namespace rakit::audio {

class BusGraph;

// How the voice of a new instance plays its sound.
struct VoiceStart {
    // Where the frames come from: decoded samples, a decoder or a stream.
    SourceStart source;
    // The step of the play position for each output frame, as a 32.32
    // fixed-point number of frames of the sound.
    std::uint64_t step = 0;
    float gain = 1.0F;
    std::uint32_t fade_in_frames = 0;
    bool loop = false;
    // The index of the bus of the voice in the bus graph.
    std::uint32_t bus = 0;
};

enum class CommandType : std::uint8_t {
    // Start the sound of `start` on `voice`. A voice that plays stops at
    // once for it.
    start,
    // Fade `voice` out over `fade_frames` frames, then stop it.
    stop,
    // Use the buses of `graph` from now on, in place of the buses before.
    set_bus_graph,
    // Pause or resume the bus with the index `bus`.
    set_bus_paused,
};

// A change from the game thread for the mixer on the audio thread.
struct Command {
    CommandType type = CommandType::start;
    std::uint32_t voice = 0;
    // Start: the number of this start, which the mixer writes to the
    // "finished" value of the voice when the voice stops.
    std::uint32_t start_number = 0;
    VoiceStart start;
    // Stop: the frames of the fade out.
    std::uint32_t fade_frames = 0;
    // Set bus graph: the new graph. The audio thread owns it from now on.
    BusGraph* graph = nullptr;
    // Set bus paused: the bus and its new pause.
    std::uint32_t bus = 0;
    bool paused = false;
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
