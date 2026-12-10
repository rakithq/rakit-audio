#include "core/mixer.hpp"

#include "core/command_queue.hpp"
#include "core/voice_source.hpp"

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
        voice = Voice{};
        voice.source.start(command.source);
        // The step is the rate of the sound over the output rate: one
        // resampler for all rates, linear for now.
        voice.step = (std::uint64_t{voice.source.sample_rate()} << fraction_bits) / sample_rate_;
        voice.active = true;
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

void Mixer::mix(VoiceSlot& slot, float* block, std::uint32_t frame_count) noexcept {
    Voice& voice = slot.voice;
    VoiceSource& source = voice.source;
    const SourceState state = source.resume();
    if (state == SourceState::ended) {
        // The end of the sound, also a sound with no frames.
        finish(slot);
        return;
    }
    if (state == SourceState::starved) {
        starve(voice);
        return;
    }
    voice.starved = false;
    for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
        if (voice.fade_frames > 0) {
            // A linear ramp that reaches 0 at the last frame of the fade.
            --voice.fade_left;
            voice.gain = voice.fade_start * static_cast<float>(voice.fade_left) /
                         static_cast<float>(voice.fade_frames);
        }
        // Linear interpolation between this frame and the next one. After the
        // last frame, the sound goes to 0.
        const float fraction = static_cast<float>(voice.position & fraction_mask) * fraction_scale;
        const Frame now = source.now();
        const Frame next = source.next();
        const float left = now.left + ((next.left - now.left) * fraction);
        const float right = now.right + ((next.right - now.right) * fraction);
        // Mono and stereo sounds go to front left and front right, the first
        // two channels of each output layout.
        float* out = block + (std::size_t{frame} * channel_count_);
        out[0] += left * voice.gain;
        out[1] += right * voice.gain;
        voice.position += voice.step;
        if (voice.fade_frames > 0 && voice.fade_left == 0) {
            finish(slot);
            return;
        }
        const auto whole_frames = static_cast<std::uint32_t>(voice.position >> fraction_bits);
        voice.position &= fraction_mask;
        if (whole_frames > 0) {
            // The voice finishes right after its last frame, so that the next
            // update sees the end.
            const SourceState moved = source.advance(whole_frames);
            if (moved == SourceState::ended) {
                finish(slot);
                return;
            }
            if (moved == SourceState::starved) {
                starve(voice);
                return;
            }
        }
    }
}

void Mixer::starve(Voice& voice) noexcept {
    if (!voice.starved) {
        voice.starved = true;
        underruns_.fetch_add(1, std::memory_order_relaxed);
    }
}

void Mixer::finish(VoiceSlot& slot) noexcept {
    slot.voice.active = false;
    slot.finished.store(true, std::memory_order_release);
}

} // namespace rakit::audio
