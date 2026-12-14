#include "core/mixer.hpp"

#include "codec/wav.hpp"
#include "core/command_queue.hpp"
#include "core/resampler.hpp"
#include "core/voice_source.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace rakit::audio {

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
        const VoiceStart& start = command.start;
        const bool fades_in = start.fade_in_frames > 0;
        const SourceStart& source = start.source;
        voice = Voice{
            .sound = source.kind == SourceKind::decoded ? source.decoded : nullptr,
            .position = 0,
            .step = start.step,
            .gain = start.gain,
            .fade = fades_in ? 0.0F : 1.0F,
            .ramp_start = 0.0F,
            .ramp_end = 1.0F,
            .ramp_frames = start.fade_in_frames,
            .ramp_left = start.fade_in_frames,
            .stopping = false,
            .loop = start.loop,
            .start_number = command.start_number,
            .active = true,
            .late = false,
            .source = VoiceSource(),
        };
        voice.source.start(source, start.loop);
        // The voice no longer uses the source of an earlier start.
        slot.applied.store(command.start_number, std::memory_order_release);
        return;
    }
    if (!voice.active) {
        return;
    }
    if (command.fade_frames == 0) {
        finish(slot);
        return;
    }
    voice.ramp_start = voice.fade;
    voice.ramp_end = 0.0F;
    voice.ramp_frames = command.fade_frames;
    voice.ramp_left = command.fade_frames;
    voice.stopping = true;
}

void Mixer::mix(VoiceSlot& slot, float* block, std::uint32_t frame_count) noexcept {
    if (slot.voice.sound == nullptr) {
        mix_source(slot, block, frame_count);
        return;
    }
    // One loop for each channel count, so that the compiler knows the
    // layout of the frames.
    if (slot.voice.sound->channel_count() == 2) {
        mix_channels<2>(slot, block, frame_count);
    } else {
        mix_channels<1>(slot, block, frame_count);
    }
}

template <std::uint32_t Channels>
void Mixer::mix_channels(VoiceSlot& slot, float* block, std::uint32_t frame_count) const noexcept {
    Voice& voice = slot.voice;
    const codec::DecodedSound& sound = *voice.sound;
    const SoundFrames frames{
        .samples = sound.samples(),
        .frame_count = sound.frame_count(),
        .channel_count = sound.channel_count(),
    };
    if ((voice.position >> position_fraction_bits) >= frames.frame_count) {
        // A sound with no frames.
        finish(slot);
        return;
    }
    for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
        if (voice.ramp_left > 0) {
            // A straight ramp that reaches its end value at its last frame.
            --voice.ramp_left;
            voice.fade = voice.ramp_end + ((voice.ramp_start - voice.ramp_end) *
                                           static_cast<float>(voice.ramp_left) /
                                           static_cast<float>(voice.ramp_frames));
        }
        const StereoFrame value = resample_channels<Channels>(frames, voice.position, voice.loop);
        const float gain = voice.gain * voice.fade;
        // Mono and stereo sounds go to front left and front right, the first
        // two channels of each output layout.
        float* out = block + (std::size_t{frame} * channel_count_);
        out[0] += value.left * gain;
        out[1] += value.right * gain;
        voice.position += voice.step;
        std::size_t index = voice.position >> position_fraction_bits;
        if (voice.loop && index >= frames.frame_count) {
            // Back by whole lengths of the sound, also when one step is
            // longer than the sound.
            index %= frames.frame_count;
            voice.position = (std::uint64_t{index} << position_fraction_bits) |
                             (voice.position & position_fraction_mask);
        }
        // The voice finishes right after its last frame, so that the next
        // update sees the end.
        if ((voice.stopping && voice.ramp_left == 0) || index >= frames.frame_count) {
            finish(slot);
            return;
        }
    }
}

void Mixer::mix_source(VoiceSlot& slot, float* block, std::uint32_t frame_count) noexcept {
    Voice& voice = slot.voice;
    VoiceSource& source = voice.source;
    const SourceState state = source.resume();
    if (state == SourceState::ended) {
        // The end of the sound, also a sound with no frames.
        finish(slot);
        return;
    }
    if (state == SourceState::late) {
        underrun(slot, frame_count);
        return;
    }
    voice.late = false;
    constexpr float fraction_scale = 1.0F / 4294967296.0F;
    for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
        if (voice.ramp_left > 0) {
            // A straight ramp that reaches its end value at its last frame.
            --voice.ramp_left;
            voice.fade = voice.ramp_end + ((voice.ramp_start - voice.ramp_end) *
                                           static_cast<float>(voice.ramp_left) /
                                           static_cast<float>(voice.ramp_frames));
        }
        // The same resampler as for decoded samples, on the four frames
        // around the play position.
        const FrameWindow& frames = source.window();
        const float fraction =
            static_cast<float>(voice.position & position_fraction_mask) * fraction_scale;
        const float left =
            hermite(frames[0].left, frames[1].left, frames[2].left, frames[3].left, fraction);
        const float right =
            hermite(frames[0].right, frames[1].right, frames[2].right, frames[3].right, fraction);
        const float gain = voice.gain * voice.fade;
        float* out = block + (std::size_t{frame} * channel_count_);
        out[0] += left * gain;
        out[1] += right * gain;
        voice.position += voice.step;
        if (voice.stopping && voice.ramp_left == 0) {
            finish(slot);
            return;
        }
        const auto whole_frames =
            static_cast<std::uint32_t>(voice.position >> position_fraction_bits);
        voice.position &= position_fraction_mask;
        if (whole_frames > 0) {
            // The voice finishes right after its last frame, so that the next
            // update sees the end.
            const SourceState moved = source.advance(whole_frames);
            if (moved == SourceState::ended) {
                finish(slot);
                return;
            }
            if (moved == SourceState::late) {
                underrun(slot, frame_count - frame - 1);
                return;
            }
        }
    }
}

void Mixer::underrun(VoiceSlot& slot, std::uint32_t silent_frames) noexcept {
    Voice& voice = slot.voice;
    if (!voice.late) {
        voice.late = true;
        underruns_.fetch_add(1, std::memory_order_relaxed);
    }
    // The fades go on in the silence, so that a stop ends the voice in its
    // time also while the stream waits.
    if (voice.ramp_left > 0) {
        voice.ramp_left -= std::min(voice.ramp_left, silent_frames);
        voice.fade = voice.ramp_end +
                     ((voice.ramp_start - voice.ramp_end) * static_cast<float>(voice.ramp_left) /
                      static_cast<float>(voice.ramp_frames));
    }
    if (voice.stopping && voice.ramp_left == 0) {
        finish(slot);
    }
}

void Mixer::finish(VoiceSlot& slot) noexcept {
    slot.voice.active = false;
    slot.finished.store(slot.voice.start_number, std::memory_order_release);
}

} // namespace rakit::audio
