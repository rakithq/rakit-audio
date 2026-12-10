#pragma once

#include "core/command_queue.hpp"
#include "core/error.hpp"
#include "core/mixer.hpp"
#include "core/source_pool.hpp"
#include "core/voice_source.hpp"

#include <cstdint>
#include <expected>
#include <span>

namespace rakit::audio {

// One event instance. Only the game thread reads or writes it.
struct Instance {
    // Counts the uses of this slot, so that a handle of an earlier use is
    // stale. Never 0, so that no handle is 0.
    std::uint32_t generation = 1;
    bool in_use = false;
    // The start command went to the mixer.
    bool start_sent = false;
    // A stop waits for the next update, with this fade.
    bool stop_requested = false;
    std::uint32_t fade_frames = 0;
    bool in_pending = false;
    std::uint32_t next_pending = 0;
    // The voice of the instance, or no_index for an event with no sound.
    std::uint32_t voice = 0;
    const SoundData* sound = nullptr;
    bool loop = false;
    // The decoder and stream slots of the voice.
    SourceTicket source;
    // The next free slot, while this one is free.
    std::uint32_t next_free = 0;
};

// The event instances and the voices that they use, on the game thread. Play
// and stop change only this state; update() sends the changes to the mixer
// through the command queue.
class InstancePool {
  public:
    // The value of an index that names nothing.
    static constexpr std::uint32_t no_index = 0xFFFFFFFFU;

    // `free_voices` is work memory with one entry for each voice.
    InstancePool(std::span<Instance> instances, std::span<VoiceSlot> voices,
                 std::span<std::uint32_t> free_voices, CommandQueue& commands,
                 SourcePool& sources) noexcept;

    // Starts a new instance of a sound at the next update, and gives its
    // handle. `sound` can be null: the instance then ends at the next update.
    // A looped sound plays until a stop. Gives Error::pool_full when no
    // instance, no voice or no decoder or stream for the sound is free.
    [[nodiscard]] std::expected<std::uint64_t, Error> play(const SoundData* sound,
                                                           bool loop) noexcept;

    // Stops an instance at the next update, with a fade of `fade_frames`
    // frames. Gives Error::invalid_argument for a handle that was never
    // given, and Error::stale_handle for an instance that ended.
    [[nodiscard]] std::expected<void, Error> stop(std::uint64_t handle,
                                                  std::uint32_t fade_frames) noexcept;

    // Frees the instances whose voices finished, then sends the waiting
    // starts and stops in call order. When the queue is full, the rest
    // waits for the next update. A stream that waits for its first blocks
    // does not hold back the instances after it.
    void update() noexcept;

  private:
    enum class PendingStep : std::uint8_t {
        // All changes of the instance went to the mixer.
        done,
        // Its stream waits for its first blocks.
        wait,
        // It ends with no sound.
        ended,
        // The command queue is full: the rest waits for the next update.
        queue_full,
    };

    // Sends the waiting changes of one pending instance.
    [[nodiscard]] PendingStep send(std::uint32_t index) noexcept;
    // The instance of `handle`: Error::invalid_argument for a handle that
    // was never given, Error::stale_handle for an instance that ended.
    [[nodiscard]] std::expected<Instance*, Error> find(std::uint64_t handle) noexcept;
    void add_pending(std::uint32_t index) noexcept;
    void free_instance(std::uint32_t index) noexcept;
    void free_voice(std::uint32_t voice) noexcept;

    std::span<Instance> instances_;
    std::span<VoiceSlot> voices_;
    std::span<std::uint32_t> free_voices_;
    std::uint32_t free_voice_count_ = 0;
    CommandQueue* commands_;
    SourcePool* sources_;
    std::uint32_t first_free_ = no_index;
    std::uint32_t first_pending_ = no_index;
    std::uint32_t last_pending_ = no_index;
};

} // namespace rakit::audio
