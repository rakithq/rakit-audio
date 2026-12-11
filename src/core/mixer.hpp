#pragma once

#include "core/command_queue.hpp"
#include "core/voice_source.hpp"

#include <atomic>
#include <cstdint>
#include <span>

namespace rakit::audio {

// The state of one voice. Only the audio thread reads or writes it.
struct Voice {
    // The play position in frames of the sound, as a 32.32 fixed-point
    // number, and the step for each output frame. For a source that decodes
    // while it plays, it holds only the fraction: the source keeps the whole
    // frames.
    std::uint64_t position = 0;
    std::uint64_t step = 0;
    float gain = 1.0F;
    // A fade out: the gain at its start, its length and the frames left.
    float fade_start = 1.0F;
    std::uint32_t fade_frames = 0;
    std::uint32_t fade_left = 0;
    bool active = false;
    // A stream block was late in the last block of the mix.
    bool late = false;
    // Last, so that the fields that the mix loop uses for each frame are
    // near the start of the slot.
    VoiceSource source;
};

// One voice and its "finished" flag, which the audio thread sets when the
// voice stops and the game thread reads.
struct VoiceSlot {
    Voice voice;
    std::atomic<bool> finished{false};
};

static_assert(std::atomic<bool>::is_always_lock_free);

// The mixer: plays voices into the output on the audio thread.
class Mixer {
  public:
    Mixer(std::span<VoiceSlot> voices, CommandQueue& commands, std::uint32_t sample_rate,
          std::uint32_t channel_count) noexcept
        : voices_(voices), commands_(&commands), sample_rate_(sample_rate),
          channel_count_(channel_count) {}

    // Applies the commands that came, then adds all voices to `block`, which
    // has `frame_count` frames of silence.
    void render_block(float* block, std::uint32_t frame_count) noexcept;

    // The times that a stream had no data in time, since the context was
    // made. Any thread can read it. There is no debug interface yet, so only
    // tests read it.
    [[nodiscard]] std::uint32_t stream_underruns() const noexcept {
        return underruns_.load(std::memory_order_relaxed);
    }

  private:
    void apply(const Command& command) noexcept;
    void mix(VoiceSlot& slot, float* block, std::uint32_t frame_count) noexcept;
    template <bool Loop>
    void mix_decoded(VoiceSlot& slot, float* block, std::uint32_t frame_count) noexcept;
    // Mixes the frames of one voice from `cursor` (see mixer.cpp).
    template <class Cursor>
    void mix_frames(VoiceSlot& slot, Cursor& cursor, float* block,
                    std::uint32_t frame_count) noexcept;
    // Counts an underrun once for each time that a stream voice has no data,
    // and moves its fade over the `silent_frames` that it does not play.
    void underrun(VoiceSlot& slot, std::uint32_t silent_frames) noexcept;
    static void finish(VoiceSlot& slot) noexcept;

    std::span<VoiceSlot> voices_;
    CommandQueue* commands_;
    std::uint32_t sample_rate_;
    std::uint32_t channel_count_;
    std::atomic<std::uint32_t> underruns_{0};
};

} // namespace rakit::audio
