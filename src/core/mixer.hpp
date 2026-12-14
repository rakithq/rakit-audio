#pragma once

#include "codec/wav.hpp"
#include "core/command_queue.hpp"
#include "core/voice_source.hpp"

#include <atomic>
#include <cstdint>
#include <span>

namespace rakit::audio {

// The state of one voice. Only the audio thread reads or writes it.
struct Voice {
    // The decoded samples of the voice, or null for a voice that decodes
    // while it plays: `source` then gives its frames.
    const codec::DecodedSound* sound = nullptr;
    // The play position in frames of the sound, as a 32.32 fixed-point
    // number, and the step for each output frame.
    std::uint64_t position = 0;
    std::uint64_t step = 0;
    float gain = 1.0F;
    // The volume of the fades, from 0 to 1, and a straight ramp of it: the
    // value at the start and at the end, the length and the frames left.
    float fade = 1.0F;
    float ramp_start = 1.0F;
    float ramp_end = 1.0F;
    std::uint32_t ramp_frames = 0;
    std::uint32_t ramp_left = 0;
    // The voice stops at the end of its ramp.
    bool stopping = false;
    bool loop = false;
    std::uint32_t start_number = 0;
    bool active = false;
    // A stream block was late in the last block of the mix.
    bool late = false;
    // Last, so that the fields that the mix uses for each frame are near the
    // start of the slot.
    VoiceSource source;
};

// One voice and its "finished" value, which the audio thread sets to the
// start number of the voice when the voice stops, and the game thread reads.
// A number in place of a flag lets the game thread give a voice that plays
// to a new instance: a stop of the old sound cannot end the new instance.
struct VoiceSlot {
    Voice voice;
    std::atomic<std::uint32_t> finished{0};
    // The start number of the last start command that the mixer applied.
    // After it, the voice no longer uses the decoder or the stream of an
    // earlier start, so the game thread can give them to another play.
    std::atomic<std::uint32_t> applied{0};
};

static_assert(std::atomic<std::uint32_t>::is_always_lock_free);

// The mixer: plays voices into the output on the audio thread.
class Mixer {
  public:
    Mixer(std::span<VoiceSlot> voices, CommandQueue& commands, std::uint32_t channel_count) noexcept
        : voices_(voices), commands_(&commands), channel_count_(channel_count) {}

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
    template <std::uint32_t Channels>
    void mix_channels(VoiceSlot& slot, float* block, std::uint32_t frame_count) const noexcept;
    // Mixes a voice that decodes while it plays, from its voice source.
    void mix_source(VoiceSlot& slot, float* block, std::uint32_t frame_count) noexcept;
    // Counts an underrun once for each time that a stream voice has no data,
    // and moves its fades over the `silent_frames` that it does not play.
    void underrun(VoiceSlot& slot, std::uint32_t silent_frames) noexcept;
    static void finish(VoiceSlot& slot) noexcept;

    std::span<VoiceSlot> voices_;
    CommandQueue* commands_;
    std::uint32_t channel_count_;
    std::atomic<std::uint32_t> underruns_{0};
};

} // namespace rakit::audio
