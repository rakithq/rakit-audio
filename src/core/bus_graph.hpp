// The bus graph: the buses of the mix on the audio thread
// (docs/adr/0010-bus-graph-filters-and-limiter.md and
// docs/adr/0014-reverb-sends-and-ducking.md). The mixer adds each voice to
// the buffer of its bus; at the end of a block, each bus filters its sum,
// plays it through its reverb, applies its volumes, and adds it to its parent
// and to the targets of its sends. The master bus writes to the output, and
// its limiter is the last step.
#pragma once

#include "core/bus_value.hpp"
#include "core/effects.hpp"
#include "core/plugins.hpp"
#include "core/reverb.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>

namespace rakit::audio {

class BusMeter;
class MonoMix;

// The frames of one mixer block. A render call fills its frames block by
// block, so that the work memory of each bus has a fixed size.
constexpr std::uint32_t block_frames = 256;

// The time of the ramps of a bus volume change, a pause and a resume, so
// that they do not click.
constexpr double bus_ramp_seconds = 0.005;

// The time of the ramp of a player volume. It is longer than a frame of a
// game with 60 frames per second, so that a slider that moves gives one
// smooth change, and not a ramp and a stop in each frame.
constexpr double player_volume_ramp_seconds = 0.02;

// The frames of a ramp of `seconds`, at least 1.
[[nodiscard]] inline std::uint32_t ramp_frames_of(double seconds, double sample_rate) noexcept {
    return std::max(std::uint32_t{1},
                    static_cast<std::uint32_t>(std::lround(seconds * sample_rate)));
}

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
    // The same for the pause of one voice (Mixer::step_pause()).
    float voice_pause_start = 1.0F;
    float voice_pause_step = 0.0F;
};

// A volume as a gain, with a straight ramp to a new value.
class RampedGain {
  public:
    RampedGain() noexcept = default;
    explicit RampedGain(float gain) noexcept : gain_(gain), target_(gain) {}

    [[nodiscard]] bool is_moving() const noexcept { return left_ > 0; }

    // The gain after the next `frames` frames.
    [[nodiscard]] float gain_after(std::uint32_t frames) const noexcept;

    // Moves to `target` over the next `frames` frames, 1 or more, from the
    // gain of now.
    void move_to(float target, std::uint32_t frames) noexcept;

    // Adds interleaved frames, times the gain, to `sum`, and moves the ramp
    // forward.
    void add(const float* frames, float* sum, std::uint32_t frame_count,
             std::uint32_t channel_count) noexcept;
    // The same, with a second gain that goes from `start` to `end` in these
    // frames.
    void add(const float* frames, float* sum, std::uint32_t frame_count,
             std::uint32_t channel_count, float start, float end) noexcept;

    // Multiplies interleaved frames by the gain, and moves the ramp forward.
    void apply(float* frames, std::uint32_t frame_count, std::uint32_t channel_count) noexcept;

    // Goes on from `old`: with its ramp when the target is the same, else
    // with a ramp of `frames` frames from its gain to the target of this one.
    void take_over(const RampedGain& old, std::uint32_t frames) noexcept;

  private:
    // Moves the ramp on by one frame.
    void step() noexcept;

    float gain_ = 1.0F;
    float target_ = 1.0F;
    // The change for each frame, and the frames left.
    float step_ = 0.0F;
    std::uint32_t left_ = 0;
};

// A send of a bus: the sound of the bus also goes to the bus `target`, with
// `gain`.
struct BusSend {
    std::uint32_t target = 0;
    // The first bus on the way of the sending bus to the output that is also
    // the target or on the way of the target. The send goes past the parents
    // before it, so it takes their player volumes itself.
    std::uint32_t joins = 0;
    float gain = 1.0F;
    // The gain of now, which the audio thread moves to `gain`.
    RampedGain level;
};

// An effect plug-in on a bus.
struct BusEffect {
    const EffectType* type = nullptr;
    void* effect = nullptr;
    // The settings of the effect in this graph, one for each setting of the
    // type.
    const float* settings = nullptr;
    // The effect is from the graph that this one replaces, and gets these
    // settings when this graph takes the state of that one.
    bool new_settings = false;
};

// The settings and the state of one bus. Only the audio thread uses it,
// after the game thread made it.
struct BusState {
    // No bus: the value of `parent` for the master bus.
    static constexpr std::uint32_t no_bus = 0xFFFFFFFFU;

    // The index of the parent bus, always lower than the index of this bus.
    std::uint32_t parent = no_bus;
    // The index of this bus in the graph that this one replaces, or no_bus
    // for a new bus.
    std::uint32_t previous = no_bus;
    Filter high_pass;
    Filter low_pass;
    // The reverb of the bus, or null. The bus then plays only its echoes.
    Reverb* reverb = nullptr;
    // The settings that the reverb moves to when this graph replaces another
    // one with the same reverb.
    double reverb_decay_seconds = 0.0;
    double reverb_damping = 0.0;
    // The effect plug-ins of the bus, in file order.
    std::span<BusEffect> effects;
    // The sends of the bus. Like the parent, each target has a lower index
    // than this bus.
    std::span<BusSend> sends;
    // The volume of the mix file or the snapshots, and on top of it the one
    // of the ducking rules and the one that the game set for the player.
    RampedGain volume;
    RampedGain ducking;
    RampedGain player_volume;
    // The pause of this bus itself, not of a parent.
    bool paused = false;
    // The volume of the voices of the bus for a pause, in frames of the
    // pause ramp: the ramp length when the voices play, 0 when they stop.
    std::uint32_t pause_level = 0;
    // The state of the current block: the pause of the bus or a parent,
    // where the voices go, and whether a voice, a child bus or a send added
    // to the buffer.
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
    // `buses` has the master bus first and each bus after its parent and
    // after the targets of its sends.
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

    // Moves the ducking volume of a bus to `gain` over `ramp_frames` frames,
    // 1 or more. A bus index that the graph does not have does nothing.
    void set_ducking(std::uint32_t bus, float gain, std::uint32_t ramp_frames) noexcept;

    // Sets the player volume that a bus of a new graph starts with, before the
    // graph goes to the audio thread.
    void start_player_volume(std::uint32_t bus, float gain) noexcept {
        buses_[bus].player_volume = RampedGain(gain);
    }

    // Moves a value of a bus to `value`, in the unit of `kind` and in the
    // limits of the mix file, over `ramp_frames` frames, 1 or more. A bus
    // index that the graph does not have does nothing, and a bus with no
    // reverb has no reverb values.
    void set_value(std::uint32_t bus, BusValue kind, double value,
                   std::uint32_t ramp_frames) noexcept;

    // True when `bus` or a parent is paused. A bus index that the graph does
    // not have gives the master bus.
    [[nodiscard]] bool is_paused(std::uint32_t bus) const noexcept;

    // True when the voices of `bus` did not play in the last block: the bus
    // or a parent was paused and the ramp out had ended.
    [[nodiscard]] bool is_stopped(std::uint32_t bus) const noexcept;

    // Tells how the graph replaces the one before. `moved_buses` gives for
    // each bus index of that graph the index here, or 0 for a bus that is
    // gone. `fades` is true when the change clicks without a fade of the
    // output.
    void set_replacement(std::span<const std::uint16_t> moved_buses, bool fades) noexcept {
        moved_buses_ = moved_buses;
        fades_ = fades;
    }
    [[nodiscard]] bool fades() const noexcept { return fades_; }
    // The index here of the bus `bus` of the graph that this one replaces.
    [[nodiscard]] std::uint32_t moved_bus(std::uint32_t bus) const noexcept {
        return bus < moved_buses_.size() ? moved_buses_[bus] : 0;
    }

    // Takes the pause and the volumes of the master bus of the graph that this
    // one replaces, so that the change does not click: for the first mix,
    // after a graph with only the master bus.
    void take_master_state(const BusGraph& old) noexcept;

    // Takes the state of each bus that `old`, the graph that this one
    // replaces, has too, and moves from its values to the ones of this graph.
    void take_state(const BusGraph& old) noexcept;

    // The frames that the output comes later than the voices: the look-ahead of
    // the limiter.
    [[nodiscard]] std::uint32_t delay_frames() const noexcept {
        return limiter_ != nullptr ? limiter_->delay_frames() : 0;
    }
    // The frames that this graph gives its sound later than `old`: the
    // look-ahead of a new limiter, which is silence at first.
    [[nodiscard]] std::uint32_t added_delay(const BusGraph& old) const noexcept {
        return old.limiter_ == nullptr ? delay_frames() : 0;
    }

    // Starts a block of `frame_count` frames: `out` is the output, with
    // silence. It moves the pause ramps forward.
    void begin_block(float* out, std::uint32_t frame_count) noexcept;

    // Where the voices of `bus` go in this block. A bus index that the graph
    // does not have gives the master bus.
    [[nodiscard]] VoiceTarget target(std::uint32_t bus) noexcept;

    // The frames that the voices of `bus` play in this block: those of
    // target(), for a voice that adds no sound.
    [[nodiscard]] std::uint32_t voice_frames(std::uint32_t bus) const noexcept {
        return buses_[bus < buses_.size() ? bus : 0].block_target.frames;
    }

    // The same for the next block, of `frame_count` frames.
    [[nodiscard]] std::uint32_t next_voice_frames(std::uint32_t bus,
                                                  std::uint32_t frame_count) const noexcept {
        const std::uint32_t index = bus < buses_.size() ? bus : 0;
        return is_paused(index) ? std::min(frame_count, buses_[index].pause_level) : frame_count;
    }

    // Ends the block: filters each bus, plays it through its reverb, applies
    // its effects and its volumes and adds it to its parent and to the targets of its sends,
    // then filters the master bus in `out`, mixes it to mono with `mono` and
    // limits it.
    // `meter` measures the output of each bus, or is null.
    void end_block(float* out, std::uint32_t frame_count, MonoMix& mono, BusMeter* meter) noexcept;

  private:
    [[nodiscard]] float* buffer_of(std::uint32_t bus) const noexcept;
    // Fills the first frames of the buffer of a bus with silence, the first
    // time that something adds to it in this block.
    void prepare(std::uint32_t bus) noexcept;
    // True when the bus gives silence for silence, and nothing in it moves.
    [[nodiscard]] static bool is_idle(const BusState& bus) noexcept;
    // Adds the buffer of a bus to the buffer of the bus `target`.
    void add(const float* buffer, std::uint32_t target) noexcept;
    // The parts of take_state() for one bus.
    void take_bus_state(const BusGraph& old, BusState& bus) const noexcept;
    void take_send_levels(std::span<const BusSend> old, std::span<BusSend> sends) const noexcept;
    // Adds `buffer`, the output of `bus`, to the targets of its sends.
    void add_to_sends(BusState& bus, const float* buffer, std::uint32_t frame_count) noexcept;
    // Filters the buffer of a bus, plays it through its reverb and applies
    // its volumes.
    void process(BusState& bus, float* buffer, std::uint32_t frame_count) const noexcept;

    std::span<BusState> buses_;
    std::span<float> buffers_;
    Limiter* limiter_ = nullptr;
    std::uint32_t channel_count_ = 2;
    std::uint32_t ramp_frames_ = 1;
    std::span<const std::uint16_t> moved_buses_;
    bool fades_ = false;
    float* out_ = nullptr;
    std::uint32_t frame_count_ = 0;
};

} // namespace rakit::audio
