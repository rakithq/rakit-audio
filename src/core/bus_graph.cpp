#include "core/bus_graph.hpp"

#include "core/effects.hpp"
#include "core/reverb.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio {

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

bool BusGraph::is_paused(std::uint32_t bus) const noexcept {
    // The parents of a bus have lower indexes, so the walk ends.
    for (std::uint32_t index = bus < buses_.size() ? bus : 0; index != BusState::no_parent;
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
    master.gain = old_master.gain;
    if (master.gain != master.target_gain) {
        master.gain_step = (master.target_gain - master.gain) / static_cast<float>(ramp_frames_);
        master.gain_ramp_left = ramp_frames_;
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
            bus.paused || (bus.parent != BusState::no_parent && buses_[bus.parent].block_paused);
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
    std::uint32_t frame = 0;
    for (; frame < frame_count && bus.gain_ramp_left > 0; ++frame) {
        --bus.gain_ramp_left;
        bus.gain = bus.gain_ramp_left == 0 ? bus.target_gain : bus.gain + bus.gain_step;
        float* samples = buffer + (std::size_t{frame} * channel_count_);
        for (std::uint32_t channel = 0; channel < channel_count_; ++channel) {
            samples[channel] *= bus.gain;
        }
    }
    if (bus.gain != 1.0F) {
        const std::span<float> rest(buffer + (std::size_t{frame} * channel_count_),
                                    std::size_t{frame_count - frame} * channel_count_);
        for (float& sample : rest) {
            sample *= bus.gain;
        }
    }
}

bool BusGraph::is_idle(const BusState& bus) noexcept {
    // A bus in a volume ramp works on, so that the ramp moves on.
    return bus.high_pass.is_silent() && bus.low_pass.is_silent() &&
           (bus.reverb == nullptr || bus.reverb->is_silent()) && bus.gain_ramp_left == 0;
}

void BusGraph::add(const float* buffer, float gain, std::uint32_t target) noexcept {
    prepare(target);
    float* sum = buffer_of(target);
    const std::size_t samples = std::size_t{frame_count_} * channel_count_;
    for (std::size_t sample = 0; sample < samples; ++sample) {
        sum[sample] += buffer[sample] * gain;
    }
}

void BusGraph::end_block(float* out, std::uint32_t frame_count) noexcept {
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
        add(buffer, 1.0F, bus.parent);
        for (const BusSend& send : bus.sends) {
            add(buffer, send.gain, send.target);
        }
    }
    process(buses_[0], out, frame_count);
    if (limiter_ != nullptr) {
        limiter_->process(out, frame_count);
    }
}

} // namespace rakit::audio
