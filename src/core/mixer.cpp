#include "core/mixer.hpp"

#include "codec/wav.hpp"
#include "core/bus_graph.hpp"
#include "core/command_queue.hpp"
#include "core/resampler.hpp"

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
    graph_->begin_block(block, frame_count);
    for (VoiceSlot& slot : voices_) {
        if (slot.voice.active) {
            if (slot.voice.waits) {
                if (graph_->is_paused(slot.voice.bus)) {
                    continue;
                }
                slot.voice.waits = false;
            }
            const VoiceTarget target = graph_->target(slot.voice.bus);
            // A voice on a paused bus keeps its position. A voice that fades
            // out for a stop ends when the pause ramp of its bus ends: the
            // rest of its fade would only wait for the resume.
            if (target.buffer != nullptr) {
                mix(slot, target);
            }
            if (slot.voice.active && slot.voice.stopping && graph_->is_stopped(slot.voice.bus)) {
                finish(slot);
            }
        }
    }
    graph_->end_block(block, frame_count);
}

void Mixer::apply(const Command& command) noexcept {
    if (command.type == CommandType::set_bus_graph) {
        command.graph->take_master_state(*graph_);
        graph_ = command.graph;
        return;
    }
    if (command.type == CommandType::set_bus_paused) {
        graph_->set_paused(command.bus, command.paused);
        return;
    }
    VoiceSlot& slot = voices_[command.voice];
    Voice& voice = slot.voice;
    if (command.type == CommandType::start) {
        const VoiceStart& start = command.start;
        const bool fades_in = start.fade_in_frames > 0;
        voice = Voice{
            .sound = start.sound,
            .position = 0,
            .step = start.step,
            .gain = start.gain,
            .fade = fades_in ? 0.0F : 1.0F,
            .ramp_start = 0.0F,
            .ramp_end = 1.0F,
            .ramp_frames = start.fade_in_frames,
            .ramp_left = start.fade_in_frames,
            .stopping = false,
            .waits = graph_->is_paused(start.bus),
            .loop = start.loop,
            .start_number = command.start_number,
            .bus = start.bus,
            .active = true,
        };
        return;
    }
    if (!voice.active) {
        return;
    }
    // A voice on a paused bus makes no sound, so a fade out would only keep
    // it until the resume.
    if (command.fade_frames == 0 || voice.waits || graph_->is_stopped(voice.bus)) {
        finish(slot);
        return;
    }
    voice.ramp_start = voice.fade;
    voice.ramp_end = 0.0F;
    voice.ramp_frames = command.fade_frames;
    voice.ramp_left = command.fade_frames;
    voice.stopping = true;
}

void Mixer::mix(VoiceSlot& slot, const VoiceTarget& target) const noexcept {
    // A loop for each channel count and for a pause ramp or none, so that
    // the compiler knows the layout of the frames, and the loop of a bus
    // that plays does no ramp work.
    const bool ramp = target.pause_step != 0.0F;
    if (slot.voice.sound->channel_count() == 2) {
        if (ramp) {
            mix_channels<2, true>(slot, target);
        } else {
            mix_channels<2, false>(slot, target);
        }
    } else if (ramp) {
        mix_channels<1, true>(slot, target);
    } else {
        mix_channels<1, false>(slot, target);
    }
}

template <std::uint32_t Channels, bool PauseRamp>
void Mixer::mix_channels(VoiceSlot& slot, VoiceTarget target) const noexcept {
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
    // Locals, so that the writes to the buffer cannot change them.
    float* const buffer = target.buffer;
    const std::uint32_t frame_count = target.frames;
    const std::size_t channel_count = channel_count_;
    for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
        if (voice.ramp_left > 0) {
            // A straight ramp that reaches its end value at its last frame.
            --voice.ramp_left;
            voice.fade = voice.ramp_end + ((voice.ramp_start - voice.ramp_end) *
                                           static_cast<float>(voice.ramp_left) /
                                           static_cast<float>(voice.ramp_frames));
        }
        const StereoFrame value = resample_channels<Channels>(frames, voice.position, voice.loop);
        const float pause =
            PauseRamp
                ? std::min(target.pause_start + (target.pause_step * static_cast<float>(frame)),
                           1.0F)
                : 1.0F;
        const float gain = voice.gain * voice.fade * pause;
        // Mono and stereo sounds go to front left and front right, the first
        // two channels of each output layout.
        float* out = buffer + (std::size_t{frame} * channel_count);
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

void Mixer::finish(VoiceSlot& slot) noexcept {
    slot.voice.active = false;
    slot.finished.store(slot.voice.start_number, std::memory_order_release);
}

} // namespace rakit::audio
