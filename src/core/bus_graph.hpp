// The bus graph: the buses of the mix on the audio thread
// (docs/adr/0010-bus-graph-filters-and-limiter.md). The mixer adds each
// voice to the buffer of its bus; at the end of a block, each bus filters
// its sum, applies its volume, and adds it to its parent. The master bus
// writes to the output, and its limiter is the last step.
#pragma once

#include "core/effects.hpp"

#include <cstdint>
#include <span>

namespace rakit::audio {

// The frames of one mixer block. A render call fills its frames block by
// block, so that the work memory of each bus has a fixed size.
constexpr std::uint32_t block_frames = 256;

// The time of the ramps of a bus volume change, a pause and a resume, so
// that they do not click.
constexpr double bus_ramp_seconds = 0.005;

// Where the voices of one bus go in the current block.
struct VoiceTarget {
    // The buffer of the bus, or null when the voices of the bus are paused:
    // they do not play and keep their position.
    float* buffer = nullptr;
    // The voices play `frames` frames, from the start of the block, with
    // the pause volume min(start + step * frame, 1).
    std::uint32_t frames = 0;
    float pause_start = 1.0F;
    float pause_step = 0.0F;
};

// The settings and the state of one bus. Only the audio thread uses it,
// after the game thread made it.
struct BusState {
    // The value of `parent` for the master bus.
    static constexpr std::uint32_t no_parent = 0xFFFFFFFFU;

    // The index of the parent bus, always lower than the index of this bus.
    std::uint32_t parent = no_parent;
    Filter high_pass;
    Filter low_pass;
    // The volume as a gain, and the ramp to a new volume: the change for
    // each frame and the frames left.
    float gain = 1.0F;
    float target_gain = 1.0F;
    float gain_step = 0.0F;
    std::uint32_t gain_ramp_left = 0;
    // The pause of this bus itself, not of a parent.
    bool paused = false;
    // The volume of the voices of the bus for a pause, in frames of the
    // pause ramp: the ramp length when the voices play, 0 when they stop.
    std::uint32_t pause_level = 0;
    // The state of the current block: the pause of the bus or a parent,
    // where the voices go, and whether a voice or a child bus added to the
    // buffer.
    bool block_paused = false;
    VoiceTarget block_target;
    bool has_input = false;
};

// The buses of one mix for the audio thread. The game thread makes it and
// gives it to the audio thread through the command queue; after that, only
// the audio thread uses it and the memory that it names.
class BusGraph {
  public:
    BusGraph() noexcept = default;
    // `buses` has the master bus first and each bus after its parent.
    // `buffers` has block_frames frames of `channel_count` channels for each
    // bus other than the master bus. `limiter` is the limiter of the master
    // bus, or null. `ramp_frames` is the length of the ramps, 1 or more.
    BusGraph(std::span<BusState> buses, std::span<float> buffers, Limiter* limiter,
             std::uint32_t channel_count, std::uint32_t ramp_frames) noexcept;

    [[nodiscard]] std::uint32_t bus_count() const noexcept {
        return static_cast<std::uint32_t>(buses_.size());
    }

    // Pauses or resumes a bus, with a ramp from the next block. A bus index
    // that the graph does not have does nothing.
    void set_paused(std::uint32_t bus, bool paused) noexcept;

    // True when `bus` or a parent is paused. A bus index that the graph does
    // not have gives the master bus.
    [[nodiscard]] bool is_paused(std::uint32_t bus) const noexcept;

    // True when the voices of `bus` did not play in the last block: the bus
    // or a parent was paused and the ramp out had ended.
    [[nodiscard]] bool is_stopped(std::uint32_t bus) const noexcept;

    // Takes the pause and the volume of the master bus of the graph that this
    // one replaces, so that the change does not click.
    void take_master_state(const BusGraph& old) noexcept;

    // Starts a block of `frame_count` frames: `out` is the output, with
    // silence. It moves the pause ramps forward.
    void begin_block(float* out, std::uint32_t frame_count) noexcept;

    // Where the voices of `bus` go in this block. A bus index that the graph
    // does not have gives the master bus.
    [[nodiscard]] VoiceTarget target(std::uint32_t bus) noexcept;

    // Ends the block: filters each bus, applies its volume and adds it to its
    // parent, then filters the master bus in `out` and limits it.
    void end_block(float* out, std::uint32_t frame_count) noexcept;

  private:
    [[nodiscard]] float* buffer_of(std::uint32_t bus) const noexcept;
    // Fills the first frames of the buffer of a bus with silence, the first
    // time that something adds to it in this block.
    void prepare(std::uint32_t bus) noexcept;
    // Filters the buffer of a bus and applies its volume.
    void process(BusState& bus, float* buffer, std::uint32_t frame_count) const noexcept;

    std::span<BusState> buses_;
    std::span<float> buffers_;
    Limiter* limiter_ = nullptr;
    std::uint32_t channel_count_ = 2;
    std::uint32_t ramp_frames_ = 1;
    float* out_ = nullptr;
    std::uint32_t frame_count_ = 0;
};

} // namespace rakit::audio
