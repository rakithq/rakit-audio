#pragma once

#include "codec/wav.hpp"
#include "core/command_queue.hpp"

#include <atomic>
#include <cstdint>
#include <span>

namespace rakit::audio {

// The state of one voice. Only the audio thread reads or writes it.
struct Voice {
    const codec::DecodedSound* sound = nullptr;
    // The play position in frames of the sound, as a 32.32 fixed-point
    // number, and the step for each output frame.
    std::uint64_t position = 0;
    std::uint64_t step = 0;
    float gain = 1.0F;
    // The volume of the fades, from 0 to 1, and a straight ramp of it: the
    // value at the start and at the end, the length and the frames left.
    float envelope = 1.0F;
    float ramp_start = 1.0F;
    float ramp_end = 1.0F;
    std::uint32_t ramp_frames = 0;
    std::uint32_t ramp_left = 0;
    // The voice stops at the end of its ramp.
    bool stopping = false;
    bool loop = false;
    std::uint32_t start_number = 0;
    bool active = false;
};

// One voice and its "finished" value, which the audio thread sets to the
// start number of the voice when the voice stops, and the game thread reads.
// A number in place of a flag lets the game thread give a voice that plays
// to a new instance: a stop of the old sound cannot end the new instance.
struct VoiceSlot {
    Voice voice;
    std::atomic<std::uint32_t> finished{0};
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

  private:
    void apply(const Command& command) noexcept;
    void mix(VoiceSlot& slot, float* block, std::uint32_t frame_count) const noexcept;
    template <std::uint32_t Channels>
    void mix_channels(VoiceSlot& slot, float* block, std::uint32_t frame_count) const noexcept;
    static void finish(VoiceSlot& slot) noexcept;

    std::span<VoiceSlot> voices_;
    CommandQueue* commands_;
    std::uint32_t channel_count_;
};

} // namespace rakit::audio
