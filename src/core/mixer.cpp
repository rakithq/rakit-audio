#include "core/mixer.hpp"

#include "codec/wav.hpp"
#include "core/bus_graph.hpp"
#include "core/command_queue.hpp"
#include "core/markers.hpp"
#include "core/panner.hpp"
#include "core/resampler.hpp"
#include "core/voice_source.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio {
namespace {

// The value of a straight ramp from `start` to `end` over `frames` frames
// with `left` frames left: `end` when none are left.
float ramp_value(float start, float end, std::uint32_t left, std::uint32_t frames) noexcept {
    return end + ((start - end) * static_cast<float>(left) / static_cast<float>(frames));
}

} // namespace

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
    if (command.type == CommandType::set_bus_ducking) {
        graph_->set_ducking(command.bus, command.ducking_gain, command.fade_frames);
        return;
    }
    if (command.type == CommandType::set_bus_value) {
        graph_->set_value(command.bus, command.value_kind, command.value, command.fade_frames);
        return;
    }
    VoiceSlot& slot = voices_[command.voice];
    Voice& voice = slot.voice;
    if (command.type == CommandType::set_values) {
        if (voice.active) {
            voice.gain_start = voice.gain;
            voice.gain_end = command.start.gain;
            voice.gain_left = ramp_frames_;
            voice.step = command.start.step;
            if (voice.spatial) {
                voice.pans_start = voice.pans;
                voice.pans_end = command.start.pans;
                voice.pans_left = ramp_frames_;
            }
            voice.filter.set(static_cast<double>(command.start.low_pass_hz),
                             static_cast<double>(command.start.high_pass_hz));
        }
        return;
    }
    if (command.type == CommandType::start) {
        const VoiceStart& start = command.start;
        const bool fades_in = start.fade_in_frames > 0;
        const SourceStart& source = start.source;
        const std::uint64_t frames = frame_count_of(source);
        voice = Voice{
            .sound = source.kind == SourceKind::decoded ? source.decoded : nullptr,
            .position = 0,
            .step = start.step,
            .gain = start.gain,
            .gain_start = start.gain,
            .gain_end = start.gain,
            .gain_left = 0,
            .fade = fades_in ? 0.0F : 1.0F,
            .ramp_start = 0.0F,
            .ramp_end = 1.0F,
            .ramp_frames = start.fade_in_frames,
            .ramp_left = start.fade_in_frames,
            .stopping = false,
            .waits = graph_->is_paused(start.bus),
            .loop = start.loop,
            .active = true,
            .late = false,
            .start_number = command.start_number,
            .bus = start.bus,
            .source = VoiceSource(),
            .markers = start.markers,
            .next_marker = 0,
            .next_marker_frame =
                start.markers.empty() ? Voice::no_marker : start.markers.front().frame,
            .sound_frames = frames == 0 ? Voice::unknown_length : frames,
            .marker_passes = 0,
            .played = false,
            .frame = 0,
            .instance = start.instance,
            .event = start.event,
            .filter = VoiceFilter(),
            .spatial = start.spatial,
            .pans = start.pans,
            .pans_start = start.pans,
            .pans_end = start.pans,
            .pans_left = 0,
            .behind = 0,
        };
        voice.filter.start(static_cast<double>(start.low_pass_hz),
                           static_cast<double>(start.high_pass_hz), sample_rate_, ramp_frames_);
        voice.source.start(source, start.loop);
        // The voice no longer uses the source of an earlier start.
        slot.applied.store(command.start_number, std::memory_order_release);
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

void Mixer::mix(VoiceSlot& slot, const VoiceTarget& target) noexcept {
    slot.voice.played = true;
    if (slot.voice.spatial) {
        mix_spatial(slot, target);
    } else if (slot.voice.filter.active()) {
        mix_filtered(slot, target);
    } else {
        mix_unfiltered(slot, target, channel_count_);
    }
    // The markers that the block reached, once for each block, so that the
    // loops of the mix keep only counts. A voice that finished sent them.
    if (slot.voice.active && !slot.voice.markers.empty()) {
        send_markers(slot.voice);
    }
}

void Mixer::mix_filtered(VoiceSlot& slot, const VoiceTarget& target) noexcept {
    constexpr std::size_t channels = 2;
    const std::span<float> buffer(filter_buffer_.data(), std::size_t{target.frames} * channels);
    std::ranges::fill(buffer, 0.0F);
    VoiceTarget local = target;
    local.buffer = buffer.data();
    // A mono sound plays the same value on its two channels: one filter
    // pass is enough.
    const Voice& voice = slot.voice;
    const bool mono = voice.sound != nullptr ? voice.sound->channel_count() == 1
                                             : voice.source.channel_count() == 1;
    mix_unfiltered(slot, local, channels);
    slot.voice.filter.process(buffer.data(), target.frames, mono);
    for (std::size_t frame = 0; frame < target.frames; ++frame) {
        float* out = target.buffer + (frame * channel_count_);
        const float left = buffer[frame * channels];
        out[0] += left;
        out[1] += mono ? left : buffer[(frame * channels) + 1];
    }
}

void Mixer::ramp_pans(Voice& voice) const noexcept {
    const std::span<float> pans(voice.pans);
    const std::span<const float> starts(voice.pans_start);
    const std::span<const float> ends(voice.pans_end);
    for (std::size_t channel = 0; channel < channel_count_; ++channel) {
        pans[channel] = ramp_value(starts[channel], ends[channel], voice.pans_left, ramp_frames_);
    }
}

void Mixer::mix_spatial(VoiceSlot& slot, const VoiceTarget& target) noexcept {
    constexpr std::size_t channels = 2;
    const std::span<float> buffer(filter_buffer_.data(), std::size_t{target.frames} * channels);
    std::ranges::fill(buffer, 0.0F);
    VoiceTarget local = target;
    local.buffer = buffer.data();
    Voice& voice = slot.voice;
    // A mono sound plays the same value on its two channels: one filter
    // pass and the left channel are enough.
    const bool mono = voice.sound != nullptr ? voice.sound->channel_count() == 1
                                             : voice.source.channel_count() == 1;
    mix_unfiltered(slot, local, channels);
    if (voice.filter.active()) {
        voice.filter.process(buffer.data(), target.frames, mono);
    }
    // A loop for each channel count, so that the compiler knows the layout
    // of the frames.
    constexpr std::uint32_t stereo = 2;
    constexpr std::uint32_t surround_5_1 = 6;
    constexpr std::uint32_t surround_7_1 = 8;
    const std::span<const float> samples(buffer);
    if (channel_count_ == stereo) {
        pan_frames<stereo>(voice, samples, target, mono);
    } else if (channel_count_ == surround_5_1) {
        pan_frames<surround_5_1>(voice, samples, target, mono);
    } else {
        pan_frames<surround_7_1>(voice, samples, target, mono);
    }
}

template <std::uint32_t Channels>
void Mixer::pan_frames(Voice& voice, std::span<const float> samples, const VoiceTarget& target,
                       bool mono) noexcept {
    constexpr std::size_t channels = 2;
    // The frames of the ramp of the shares, then the frames with fixed
    // shares.
    std::size_t frame = 0;
    const auto add_frame = [&](std::span<const float, Channels> shares) noexcept {
        const float left = samples[frame * channels];
        const float sample = mono ? left : 0.5F * (left + samples[(frame * channels) + 1]);
        float* out = target.buffer + (frame * Channels);
        for (std::size_t channel = 0; channel < Channels; ++channel) {
            out[channel] += sample * shares[channel];
        }
    };
    for (; frame < target.frames && voice.pans_left > 0; ++frame) {
        // A straight ramp that reaches its end values at its last frame.
        --voice.pans_left;
        ramp_pans(voice);
        add_frame(std::span<const float>(voice.pans).first<Channels>());
    }
    std::array<float, Channels> shares{};
    std::ranges::copy(std::span<const float>(voice.pans).first<Channels>(), shares.begin());
    for (; frame < target.frames; ++frame) {
        add_frame(shares);
    }
}

void Mixer::mix_unfiltered(VoiceSlot& slot, const VoiceTarget& target,
                           std::size_t stride) noexcept {
    // A loop for each channel count and for a ramp or none, so that the
    // compiler knows the layout of the frames, and the loop of a voice whose
    // values do not change does no ramp work.
    const bool ramp = target.pause_step != 0.0F || slot.voice.gain_left > 0;
    if (slot.voice.sound == nullptr && slot.voice.source.channel_count() == 2) {
        if (ramp) {
            mix_source<2, true>(slot, target, stride);
        } else {
            mix_source<2, false>(slot, target, stride);
        }
    } else if (slot.voice.sound == nullptr) {
        if (ramp) {
            mix_source<1, true>(slot, target, stride);
        } else {
            mix_source<1, false>(slot, target, stride);
        }
    } else if (slot.voice.sound->channel_count() == 2) {
        if (ramp) {
            mix_channels<2, true>(slot, target, stride);
        } else {
            mix_channels<2, false>(slot, target, stride);
        }
    } else if (ramp) {
        mix_channels<1, true>(slot, target, stride);
    } else {
        mix_channels<1, false>(slot, target, stride);
    }
}

float Mixer::ramp_gain(Voice& voice, const VoiceTarget& target,
                       std::uint32_t frame) const noexcept {
    if (voice.gain_left > 0) {
        // A straight ramp that reaches its end value at its last frame.
        --voice.gain_left;
        voice.gain = ramp_value(voice.gain_start, voice.gain_end, voice.gain_left, ramp_frames_);
    }
    return voice.gain *
           std::min(target.pause_start + (target.pause_step * static_cast<float>(frame)), 1.0F);
}

template <std::uint32_t Channels, bool Ramp>
void Mixer::mix_channels(VoiceSlot& slot, VoiceTarget target, std::size_t stride) noexcept {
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
    const std::size_t channel_count = stride;
    for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
        if (voice.ramp_left > 0) {
            // A straight ramp that reaches its end value at its last frame.
            --voice.ramp_left;
            voice.fade =
                ramp_value(voice.ramp_start, voice.ramp_end, voice.ramp_left, voice.ramp_frames);
        }
        const StereoFrame value = resample_channels<Channels>(frames, voice.position, voice.loop);
        const float gain = (Ramp ? ramp_gain(voice, target, frame) : voice.gain) * voice.fade;
        // Mono and stereo sounds go to front left and front right, the first
        // two channels of each output layout.
        float* out = buffer + (std::size_t{frame} * channel_count);
        out[0] += value.left * gain;
        out[1] += value.right * gain;
        voice.position += voice.step;
        std::size_t index = voice.position >> position_fraction_bits;
        if (voice.loop && index >= frames.frame_count) {
            // Back by whole lengths of the sound, also when one step is
            // longer than the sound. Each one is a pass of the markers.
            voice.marker_passes += static_cast<std::uint32_t>(index / frames.frame_count);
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

void Mixer::move_frame(Voice& voice, std::uint64_t frames) noexcept {
    voice.frame += frames;
    if (voice.loop && voice.frame >= voice.sound_frames) {
        voice.marker_passes += static_cast<std::uint32_t>(voice.frame / voice.sound_frames);
        voice.frame %= voice.sound_frames;
    }
}

template <std::uint32_t Channels, bool Ramp>
std::uint32_t Mixer::mix_source_part(Voice& voice, const VoiceTarget& target, std::size_t stride,
                                     const SourcePart& part) noexcept {
    constexpr float fraction_scale = 1.0F / 4294967296.0F;
    // The same resampler as for decoded samples, on the four frames around
    // the play position.
    const auto sample_at = [](const float* before, std::uint64_t position) noexcept {
        const float* first = before + (position >> position_fraction_bits);
        const std::uint64_t fraction = position & position_fraction_mask;
        return fraction == 0 ? first[1]
                             : hermite(first[0], first[1], first[2], first[3],
                                       static_cast<float>(fraction) * fraction_scale);
    };
    // Locals, so that the writes to the buffer cannot change them.
    const float* const left = source_buffer_.left.data();
    const float* const right = source_buffer_.right.data();
    const std::uint64_t step = voice.step;
    std::uint64_t position = part.position;
    float* out = target.buffer + (std::size_t{part.first} * stride);
    const std::uint32_t count = part.end - part.first;
    if (!Ramp && voice.ramp_left == 0 && !voice.stopping) {
        const float gain = voice.gain * voice.fade;
        for (std::uint32_t index = 0; index < count; ++index) {
            const float value = sample_at(left, position);
            out[0] += value * gain;
            out[1] += (Channels == 2 ? sample_at(right, position) : value) * gain;
            out += stride;
            position += step;
        }
        return count;
    }
    for (std::uint32_t index = 0; index < count; ++index) {
        if (voice.ramp_left > 0) {
            // A straight ramp that reaches its end value at its last frame.
            --voice.ramp_left;
            voice.fade =
                ramp_value(voice.ramp_start, voice.ramp_end, voice.ramp_left, voice.ramp_frames);
        }
        const float gain =
            (Ramp ? ramp_gain(voice, target, part.first + index) : voice.gain) * voice.fade;
        const float value = sample_at(left, position);
        out[0] += value * gain;
        out[1] += (Channels == 2 ? sample_at(right, position) : value) * gain;
        out += stride;
        position += step;
        if (voice.stopping && voice.ramp_left == 0) {
            return index + 1;
        }
    }
    return count;
}

template <std::uint32_t Channels, bool Ramp>
void Mixer::mix_source(VoiceSlot& slot, const VoiceTarget& target, std::size_t stride) noexcept {
    Voice& voice = slot.voice;
    VoiceSource& source = voice.source;
    constexpr std::uint64_t one_frame = std::uint64_t{1} << position_fraction_bits;
    constexpr std::uint64_t max_position =
        (std::uint64_t{SourceBuffer::max_advance} << position_fraction_bits) |
        position_fraction_mask;
    std::uint32_t done = 0;
    // A part that moves the source on can have no frame of the block.
    while (done < target.frames || voice.behind > 0) {
        // The positions count from the frame that the source is at. A part
        // ends with the block, or where its next frame would play after the
        // frames that one read gives.
        const std::uint64_t start =
            (std::uint64_t{voice.behind} << position_fraction_bits) | voice.position;
        SourcePart part{.first = done, .end = target.frames, .position = start};
        if (start > max_position) {
            part.end = done;
        } else if (voice.step > 0) {
            part.end = static_cast<std::uint32_t>(std::min<std::uint64_t>(
                target.frames, done + ((max_position - start) / voice.step) + 1));
        }
        const std::uint64_t whole =
            (start + (voice.step * (part.end - part.first))) >> position_fraction_bits;
        const auto wanted =
            static_cast<std::uint32_t>(std::min<std::uint64_t>(whole, SourceBuffer::max_advance));
        const SourceRead read = source.read(source_buffer_, wanted);
        const bool late = !read.ended && read.frames < wanted + SourceBuffer::frames_ahead;
        // The frames where the voice can play. While more frames come, the
        // resampler needs the two frames after the play position.
        const std::uint32_t playable =
            late ? read.frames - std::min(read.frames, SourceBuffer::frames_ahead - 1)
                 : read.frames;
        if (start >= playable * one_frame) {
            part.end = part.first;
        } else if (voice.step > 0) {
            part.end = static_cast<std::uint32_t>(std::min<std::uint64_t>(
                part.end, part.first + (((playable * one_frame) - 1 - start) / voice.step) + 1));
        }
        voice.late = voice.late && part.end == part.first;
        const std::uint32_t mixed = mix_source_part<Channels, Ramp>(voice, target, stride, part);
        done += mixed;
        if (voice.stopping && voice.ramp_left == 0) {
            // The markers up to the last frame that played.
            move_frame(voice, ((start + (voice.step * (mixed - 1))) >> position_fraction_bits) -
                                  voice.behind);
            finish(slot);
            return;
        }
        const std::uint64_t end = start + (voice.step * mixed);
        const auto end_frame = static_cast<std::uint32_t>(end >> position_fraction_bits);
        // The voice finishes right after its last frame, so that the next
        // update sees the end.
        if (read.ended && end_frame >= read.frames) {
            end_source(slot);
            return;
        }
        move_frame(voice, end_frame - voice.behind);
        const std::uint32_t advance = std::min(late ? playable : wanted, end_frame);
        source.advance(source_buffer_, advance);
        voice.behind = end_frame - advance;
        voice.position = end & position_fraction_mask;
        if (late) {
            underrun(slot, target.frames - done);
            return;
        }
    }
}

void Mixer::underrun(VoiceSlot& slot, std::uint32_t silent_frames) noexcept {
    Voice& voice = slot.voice;
    if (!voice.late) {
        voice.late = true;
        underruns_.fetch_add(1, std::memory_order_relaxed);
    }
    // The fades and the gain ramp go on in the silence, so that a stop ends
    // the voice in its time also while the stream waits.
    if (voice.gain_left > 0) {
        voice.gain_left -= std::min(voice.gain_left, silent_frames);
        voice.gain = ramp_value(voice.gain_start, voice.gain_end, voice.gain_left, ramp_frames_);
    }
    if (voice.ramp_left > 0) {
        voice.ramp_left -= std::min(voice.ramp_left, silent_frames);
        voice.fade =
            ramp_value(voice.ramp_start, voice.ramp_end, voice.ramp_left, voice.ramp_frames);
    }
    if (voice.stopping && voice.ramp_left == 0) {
        finish(slot);
    }
}

void Mixer::reach_markers(Voice& voice, std::uint64_t frame) noexcept {
    const std::span<const MarkerPoint> points = voice.markers;
    while (voice.next_marker < points.size() && points[voice.next_marker].frame <= frame) {
        const MarkerPoint& point = points[voice.next_marker];
        if (!markers_->push(MarkerReached{
                .instance = voice.instance,
                .marker = point.marker,
                .event = voice.event,
                .end = point.end,
            })) {
            dropped_markers_.fetch_add(1, std::memory_order_relaxed);
        }
        ++voice.next_marker;
    }
    voice.next_marker_frame =
        voice.next_marker < points.size() ? points[voice.next_marker].frame : Voice::no_marker;
}

void Mixer::end_source(VoiceSlot& slot) noexcept {
    // At the end of the sound, the markers up to the end fire; after a
    // failed read, only the ones that played.
    if (!slot.voice.source.failed()) {
        slot.voice.frame = slot.voice.sound_frames;
    }
    finish(slot);
}

void Mixer::send_markers(Voice& voice) noexcept {
    for (; voice.marker_passes > 0; --voice.marker_passes) {
        // The rest of a pass, then the next pass from its first point.
        reach_markers(voice, voice.sound_frames);
        voice.next_marker = 0;
        voice.next_marker_frame = voice.markers.front().frame;
    }
    const std::uint64_t frame =
        voice.sound != nullptr ? voice.position >> position_fraction_bits : voice.frame;
    if (frame >= voice.next_marker_frame) {
        reach_markers(voice, frame);
    }
}

void Mixer::finish(VoiceSlot& slot) noexcept {
    // The markers come before the "finished" value, so that the game thread
    // gives them before the "ended" notification.
    if (slot.voice.played && !slot.voice.markers.empty()) {
        send_markers(slot.voice);
    }
    slot.voice.active = false;
    slot.finished.store(slot.voice.start_number, std::memory_order_release);
}

} // namespace rakit::audio
