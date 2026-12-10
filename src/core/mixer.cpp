#include "core/mixer.hpp"

#include "codec/wav.hpp"
#include "core/command_queue.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace rakit::audio {
namespace {

constexpr unsigned fraction_bits = 32;
constexpr std::uint64_t fraction_mask = (std::uint64_t{1} << fraction_bits) - 1;
// 2^-32, to change the fraction of a position to a float.
constexpr float fraction_scale = 1.0F / 4294967296.0F;

} // namespace

void Mixer::render_block(float* block, std::uint32_t frame_count) noexcept {
    Command command;
    while (commands_->pop(command)) {
        apply(command);
    }
    for (VoiceSlot& slot : voices_) {
        if (slot.voice.active) {
            mix(slot, block, frame_count);
        }
    }
}

void Mixer::apply(const Command& command) noexcept {
    VoiceSlot& slot = voices_[command.voice];
    Voice& voice = slot.voice;
    if (command.type == CommandType::start) {
        // The step is the rate of the sound over the output rate: one
        // resampler for all rates, linear for now.
        voice = Voice{
            .sound = command.sound,
            .position = 0,
            .step = (std::uint64_t{command.sound->sample_rate()} << fraction_bits) / sample_rate_,
            .gain = 1.0F,
            .fade_start = 1.0F,
            .fade_frames = 0,
            .fade_left = 0,
            .active = true,
        };
        return;
    }
    if (!voice.active) {
        return;
    }
    if (command.fade_frames == 0) {
        finish(slot);
        return;
    }
    voice.fade_start = voice.gain;
    voice.fade_frames = command.fade_frames;
    voice.fade_left = command.fade_frames;
}

void Mixer::mix(VoiceSlot& slot, float* block, std::uint32_t frame_count) const noexcept {
    Voice& voice = slot.voice;
    const codec::DecodedSound& sound = *voice.sound;
    const float* samples = sound.samples();
    const std::size_t sound_frames = sound.frame_count();
    const bool stereo = sound.channel_count() == 2;
    if ((voice.position >> fraction_bits) >= sound_frames) {
        // A sound with no frames.
        finish(slot);
        return;
    }
    for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
        const std::size_t index = voice.position >> fraction_bits;
        if (voice.fade_frames > 0) {
            // A linear ramp that reaches 0 at the last frame of the fade.
            --voice.fade_left;
            voice.gain = voice.fade_start * static_cast<float>(voice.fade_left) /
                         static_cast<float>(voice.fade_frames);
        }
        // Linear interpolation between this frame and the next one. After the
        // last frame, the sound goes to 0.
        const float fraction = static_cast<float>(voice.position & fraction_mask) * fraction_scale;
        const bool has_next = index + 1 < sound_frames;
        float left = 0.0F;
        float right = 0.0F;
        if (stereo) {
            const float left_now = samples[index * 2];
            const float right_now = samples[(index * 2) + 1];
            const float left_next = has_next ? samples[(index * 2) + 2] : 0.0F;
            const float right_next = has_next ? samples[(index * 2) + 3] : 0.0F;
            left = left_now + ((left_next - left_now) * fraction);
            right = right_now + ((right_next - right_now) * fraction);
        } else {
            const float now = samples[index];
            const float next = has_next ? samples[index + 1] : 0.0F;
            left = now + ((next - now) * fraction);
            right = left;
        }
        // Mono and stereo sounds go to front left and front right, the first
        // two channels of each output layout.
        float* out = block + (std::size_t{frame} * channel_count_);
        out[0] += left * voice.gain;
        out[1] += right * voice.gain;
        voice.position += voice.step;
        // The voice finishes right after its last frame, so that the next
        // update sees the end.
        if ((voice.fade_frames > 0 && voice.fade_left == 0) ||
            (voice.position >> fraction_bits) >= sound_frames) {
            finish(slot);
            return;
        }
    }
}

void Mixer::finish(VoiceSlot& slot) noexcept {
    slot.voice.active = false;
    slot.finished.store(true, std::memory_order_release);
}

} // namespace rakit::audio
