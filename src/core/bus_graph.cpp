#include "core/bus_graph.hpp"

#include "core/bus_meter.hpp"

#include "core/bus_value.hpp"
#include "core/effects.hpp"
#include "core/mono_mix.hpp"
#include "core/reverb.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio {

void RampedGain::move_to(float target, std::uint32_t frames) noexcept {
    target_ = target;
    step_ = (target - gain_) / static_cast<float>(frames);
    left_ = frames;
}

void RampedGain::take_over(const RampedGain& old, std::uint32_t frames) noexcept {
    const float target = target_;
    *this = old;
    if (target_ != target) {
        move_to(target, frames);
    }
}

float RampedGain::gain_after(std::uint32_t frames) const noexcept {
    return left_ <= frames ? target_ : target_ - (step_ * static_cast<float>(left_ - frames));
}

void RampedGain::step() noexcept {
    --left_;
    // From the target, so that the rounding errors of a long ramp do not add
    // up to a step at its end.
    gain_ = target_ - (step_ * static_cast<float>(left_));
}

void RampedGain::add(const float* frames, float* sum, std::uint32_t frame_count,
                     std::uint32_t channel_count) noexcept {
    const std::size_t samples = std::size_t{frame_count} * channel_count;
    std::size_t sample = 0;
    while (sample < samples && left_ > 0) {
        step();
        for (std::uint32_t channel = 0; channel < channel_count; ++channel, ++sample) {
            sum[sample] += frames[sample] * gain_;
        }
    }
    // A local, so that the writes to the samples cannot change it.
    const float gain = gain_;
    for (; sample < samples; ++sample) {
        sum[sample] += frames[sample] * gain;
    }
}

void RampedGain::add(const float* frames, float* sum, std::uint32_t frame_count,
                     std::uint32_t channel_count, float start, float end) noexcept {
    const float change = (end - start) / static_cast<float>(frame_count);
    for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
        if (left_ > 0) {
            step();
        }
        const float gain = gain_ * (start + (change * static_cast<float>(frame + 1)));
        const std::size_t first = std::size_t{frame} * channel_count;
        for (std::uint32_t channel = 0; channel < channel_count; ++channel) {
            sum[first + channel] += frames[first + channel] * gain;
        }
    }
}

void RampedGain::apply(float* frames, std::uint32_t frame_count,
                       std::uint32_t channel_count) noexcept {
    std::uint32_t frame = 0;
    for (; frame < frame_count && left_ > 0; ++frame) {
        step();
        float* samples = frames + (std::size_t{frame} * channel_count);
        for (std::uint32_t channel = 0; channel < channel_count; ++channel) {
            samples[channel] *= gain_;
        }
    }
    if (gain_ != 1.0F) {
        // A local, so that the writes to the samples cannot change it.
        const float gain = gain_;
        const std::span<float> rest(frames + (std::size_t{frame} * channel_count),
                                    std::size_t{frame_count - frame} * channel_count);
        for (float& sample : rest) {
            sample *= gain;
        }
    }
}

BusGraph::BusGraph(std::span<BusState> buses, std::span<float> buffers, Limiter* limiter,
                   std::uint32_t channel_count, std::uint32_t ramp_frames) noexcept
    : buses_(buses), buffers_(buffers), limiter_(limiter), channel_count_(channel_count),
      ramp_frames_(ramp_frames) {
    for (BusState& bus : buses_) {
        bus.pause_level = ramp_frames_;
    }
}

void BusGraph::set_paused(std::uint32_t bus, bool paused) noexcept {
    if (bus < buses_.size()) {
        buses_[bus].paused = paused;
    }
}

void BusGraph::set_ducking(std::uint32_t bus, float gain, std::uint32_t ramp_frames) noexcept {
    if (bus < buses_.size()) {
        buses_[bus].ducking.move_to(gain, ramp_frames);
    }
}

void BusGraph::set_value(std::uint32_t bus, BusValue kind, double value,
                         std::uint32_t ramp_frames) noexcept {
    if (bus >= buses_.size()) {
        return;
    }
    BusState& state = buses_[bus];
    switch (kind) {
    case BusValue::volume:
        state.volume.move_to(static_cast<float>(value), ramp_frames);
        break;
    case BusValue::player_volume:
        state.player_volume.move_to(static_cast<float>(value), ramp_frames);
        break;
    case BusValue::low_pass:
        state.low_pass.set_cutoff(value, ramp_frames);
        break;
    case BusValue::high_pass:
        state.high_pass.set_cutoff(value, ramp_frames);
        break;
    case BusValue::reverb_decay:
        if (state.reverb != nullptr) {
            state.reverb->set_decay_seconds(value, ramp_frames);
        }
        break;
    case BusValue::reverb_damping:
        if (state.reverb != nullptr) {
            state.reverb->set_damping(value, ramp_frames);
        }
        break;
    }
}

bool BusGraph::is_paused(std::uint32_t bus) const noexcept {
    // The parents of a bus have lower indexes, so the walk ends.
    for (std::uint32_t index = bus < buses_.size() ? bus : 0; index != BusState::no_bus;
         index = buses_[index].parent) {
        if (buses_[index].paused) {
            return true;
        }
    }
    return false;
}

bool BusGraph::is_stopped(std::uint32_t bus) const noexcept {
    // The state of the last block, not the pause flags: a resume that came
    // after it does not make its voices play yet.
    const BusState& state = buses_[bus < buses_.size() ? bus : 0];
    return state.pause_level == 0 && state.block_paused;
}

void BusGraph::take_master_state(const BusGraph& old) noexcept {
    const BusState& old_master = old.buses_[0];
    BusState& master = buses_[0];
    master.paused = old_master.paused;
    master.block_paused = old_master.block_paused;
    master.pause_level = old_master.pause_level;
    master.volume.take_over(old_master.volume, ramp_frames_);
    master.player_volume.take_over(old_master.player_volume, ramp_frames_);
}

void BusGraph::take_state(const BusGraph& old) noexcept {
    for (BusState& bus : buses_) {
        if (bus.previous != BusState::no_bus) {
            take_bus_state(old, bus);
        }
    }
    if (limiter_ != nullptr && old.limiter_ != nullptr) {
        limiter_->take_over(*old.limiter_, ramp_frames_);
    }
}

void BusGraph::take_bus_state(const BusGraph& old, BusState& bus) const noexcept {
    const BusState& old_bus = old.buses_[bus.previous];
    bus.paused = old_bus.paused;
    bus.block_paused = old_bus.block_paused;
    bus.pause_level = old_bus.pause_level;
    bus.high_pass.take_over(old_bus.high_pass, ramp_frames_);
    bus.low_pass.take_over(old_bus.low_pass, ramp_frames_);
    bus.volume.take_over(old_bus.volume, ramp_frames_);
    bus.ducking.take_over(old_bus.ducking, ramp_frames_);
    bus.player_volume.take_over(old_bus.player_volume, ramp_frames_);
    take_send_levels(old_bus.sends, bus.sends);
    if (bus.reverb != nullptr && bus.reverb == old_bus.reverb) {
        bus.reverb->set_levels(bus.reverb_decay_seconds, bus.reverb_damping, ramp_frames_);
    }
    for (const BusEffect& effect : bus.effects) {
        if (effect.new_settings) {
            effect.type->set_settings(effect.effect, effect.settings);
        }
    }
}

void BusGraph::take_send_levels(std::span<const BusSend> old,
                                std::span<BusSend> sends) const noexcept {
    for (BusSend& send : sends) {
        const auto before = std::ranges::find_if(old, [&](const BusSend& old_send) noexcept {
            return moved_bus(old_send.target) == send.target;
        });
        // A new send comes in from silence.
        send.level.take_over(before == old.end() ? RampedGain(0.0F) : before->level, ramp_frames_);
    }
}

float* BusGraph::buffer_of(std::uint32_t bus) const noexcept {
    if (bus == 0) {
        return out_;
    }
    return buffers_.data() + (std::size_t{bus - 1} * block_frames * channel_count_);
}

void BusGraph::begin_block(float* out, std::uint32_t frame_count) noexcept {
    out_ = out;
    frame_count_ = frame_count;
    const auto ramp = static_cast<float>(ramp_frames_);
    for (std::size_t index = 0; index < buses_.size(); ++index) {
        BusState& bus = buses_[index];
        // A pause of a parent pauses its children. The parents come first,
        // so their state of this block is known.
        const bool paused =
            bus.paused || (bus.parent != BusState::no_bus && buses_[bus.parent].block_paused);
        bus.block_paused = paused;
        bus.has_input = false;
        VoiceTarget& target = bus.block_target;
        target.buffer = buffer_of(static_cast<std::uint32_t>(index));
        target.frames = frame_count;
        target.pause_start = 1.0F;
        target.pause_step = 0.0F;
        // Each frame that a voice plays has a pause volume above 0, so that
        // the voice plays on from the same frame after a resume.
        if (!paused && bus.pause_level < ramp_frames_) {
            target.pause_start = static_cast<float>(bus.pause_level + 1) / ramp;
            target.pause_step = 1.0F / ramp;
            bus.pause_level = std::min(ramp_frames_, bus.pause_level + frame_count);
        } else if (paused && bus.pause_level == 0) {
            target.buffer = nullptr;
            target.frames = 0;
        } else if (paused) {
            target.frames = std::min(frame_count, bus.pause_level);
            target.pause_start = static_cast<float>(bus.pause_level) / ramp;
            target.pause_step = -1.0F / ramp;
            bus.pause_level -= target.frames;
        }
    }
}

void BusGraph::prepare(std::uint32_t bus) noexcept {
    BusState& state = buses_[bus];
    if (!state.has_input && bus != 0) {
        // The output of the master bus has silence already.
        std::fill_n(buffer_of(bus), std::size_t{frame_count_} * channel_count_, 0.0F);
    }
    state.has_input = true;
}

VoiceTarget BusGraph::target(std::uint32_t bus) noexcept {
    const std::uint32_t index = bus < buses_.size() ? bus : 0;
    const VoiceTarget& target = buses_[index].block_target;
    if (target.buffer != nullptr) {
        prepare(index);
    }
    return target;
}

void BusGraph::process(BusState& bus, float* buffer, std::uint32_t frame_count) const noexcept {
    bus.high_pass.process(buffer, frame_count, channel_count_);
    bus.low_pass.process(buffer, frame_count, channel_count_);
    if (bus.reverb != nullptr) {
        bus.reverb->process(buffer, frame_count);
    }
    for (const BusEffect& effect : bus.effects) {
        effect.type->process(effect.effect, buffer, frame_count);
    }
    bus.volume.apply(buffer, frame_count, channel_count_);
    bus.ducking.apply(buffer, frame_count, channel_count_);
    bus.player_volume.apply(buffer, frame_count, channel_count_);
}

bool BusGraph::is_idle(const BusState& bus) noexcept {
    // A bus with a value that moves works on, so that the move goes on.
    const bool moves = bus.high_pass.is_moving() || bus.low_pass.is_moving() ||
                       (bus.reverb != nullptr && bus.reverb->is_moving()) ||
                       bus.volume.is_moving() || bus.ducking.is_moving() ||
                       bus.player_volume.is_moving();
    // The state of an effect plug-in is not known: it can have a tail.
    return !moves && bus.effects.empty() && bus.high_pass.is_silent() && bus.low_pass.is_silent() &&
           (bus.reverb == nullptr || bus.reverb->is_silent());
}

void BusGraph::add(const float* buffer, std::uint32_t target) noexcept {
    prepare(target);
    float* sum = buffer_of(target);
    const std::size_t samples = std::size_t{frame_count_} * channel_count_;
    for (std::size_t sample = 0; sample < samples; ++sample) {
        sum[sample] += buffer[sample];
    }
}

void BusGraph::add_to_sends(BusState& bus, const float* buffer,
                            std::uint32_t frame_count) noexcept {
    for (BusSend& send : bus.sends) {
        // The parents come later in the block, so their ramps are still at its
        // start.
        float start = 1.0F;
        float end = 1.0F;
        for (std::uint32_t parent = bus.parent; parent != send.joins;
             parent = buses_[parent].parent) {
            start *= buses_[parent].player_volume.gain_after(0);
            end *= buses_[parent].player_volume.gain_after(frame_count);
        }
        prepare(send.target);
        float* sum = buffer_of(send.target);
        if (start == 1.0F && end == 1.0F) {
            send.level.add(buffer, sum, frame_count, channel_count_);
        } else {
            send.level.add(buffer, sum, frame_count, channel_count_, start, end);
        }
    }
}

void BusGraph::end_block(float* out, std::uint32_t frame_count, MonoMix& mono,
                         BusMeter* meter) noexcept {
    out_ = out;
    // The children and the buses that send have higher indexes than the bus
    // that they go to, so each bus has its whole sum when its turn comes.
    for (std::size_t index = buses_.size(); index-- > 1;) {
        BusState& bus = buses_[index];
        if (!bus.has_input && is_idle(bus)) {
            continue;
        }
        const auto bus_index = static_cast<std::uint32_t>(index);
        prepare(bus_index);
        float* buffer = buffer_of(bus_index);
        process(bus, buffer, frame_count);
        if (meter != nullptr) {
            meter->measure(bus_index, buffer, frame_count);
        }
        add(buffer, bus.parent);
        add_to_sends(bus, buffer, frame_count);
    }
    process(buses_[0], out, frame_count);
    mono.process(out, frame_count, channel_count_);
    if (limiter_ != nullptr) {
        limiter_->process(out, frame_count);
    }
    if (meter != nullptr) {
        meter->measure(0, out, frame_count);
    }
}

} // namespace rakit::audio
