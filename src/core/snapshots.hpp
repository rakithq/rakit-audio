// The snapshots of the mix on the game thread
// (docs/adr/0015-snapshots.md): each one sets values of buses while the game
// has it active. Each update moves the fades, blends the values in priority
// order, and sends the new values to the bus graph.
#pragma once

#include "core/bus_value.hpp"
#include "core/command_queue.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio {

// The scale in which a value fades: a cutoff in octaves (the base 2 logarithm
// of its Hz), and each other value as it is.
[[nodiscard]] double to_fade_scale(BusValue kind, double value) noexcept;

// A value that a snapshot sets.
struct SnapshotValue {
    // The place of the value in the list of blended values.
    std::uint32_t place = 0;
    // In the scale of its fade.
    double value = 0.0;
};

// One snapshot and its state.
struct Snapshot {
    std::span<const SnapshotValue> values;
    // The time from no effect to the full one, and back.
    double fade_seconds = 0.0;
    bool active = false;
    // How much of its values the snapshot gives now, from 0 to 1, and the
    // time that the last step moved it.
    double amount = 0.0;
    double moved_seconds = 0.0;
};

// A value of a bus that one or more snapshots set.
struct BlendedValue {
    std::uint32_t bus = 0;
    BusValue kind = BusValue::volume;
    // The value of the mix file, and where its fades start, in the scale of
    // the fade. They differ for a filter that is off in the mix file: a fade
    // starts from a filter that is fully open.
    double base = 0.0;
    double fade_base = 0.0;
    // The value of now, the time of the ramp to it, and the last value that
    // went to the audio thread.
    double value = 0.0;
    double ramp_seconds = 0.0;
    double sent_value = 0.0;
    // Work values of a step: the blend, the longest move of the snapshots
    // that set the value, and whether one of them has an effect.
    double blend = 0.0;
    double moved_seconds = 0.0;
    bool changed = false;
};

class Snapshots {
  public:
    Snapshots() noexcept = default;
    // `snapshots` come in the order in which they apply: a later one sets its
    // values over an earlier one. `ramp_frames` is the shortest ramp of a
    // value change.
    Snapshots(std::span<Snapshot> snapshots, std::span<BlendedValue> values, double sample_rate,
              std::uint32_t ramp_frames) noexcept
        : snapshots_(snapshots), values_(values), sample_rate_(sample_rate),
          ramp_frames_(ramp_frames) {}

    [[nodiscard]] std::size_t size() const noexcept { return snapshots_.size(); }

    // Turns the snapshot with the index `snapshot` on or off. The next step()
    // starts its fade, from the amount of now.
    void set_active(std::size_t snapshot, bool active) noexcept {
        snapshots_[snapshot].active = active;
    }

    // Moves the fades over `seconds` of game time, 100 ms at most, and blends
    // the values: from the value of the mix file, each snapshot with an
    // effect moves the value towards its own by its amount.
    void step(double seconds) noexcept;

    // Blends the values at the amounts of now, for a bus graph that starts
    // with them: send_commands() has nothing to send.
    void start_from_amounts() noexcept;

    // Sets each volume that the snapshots can change in `gains`, which has
    // one gain for each bus index.
    void set_volumes(std::span<float> gains) const noexcept;

    // Sends the values that changed to the audio thread, each with a ramp
    // over the time that its snapshots moved. Gives false when the queue is
    // full: the rest waits for the next call, which starts with it.
    bool send_commands(CommandQueue& commands) noexcept;

  private:
    // Moves the fades. Gives false when no fade moves.
    bool step_fades(double seconds) noexcept;
    // Blends the values at the amounts of now.
    void blend() noexcept;

    std::span<Snapshot> snapshots_;
    std::span<BlendedValue> values_;
    double sample_rate_ = 1.0;
    std::uint32_t ramp_frames_ = 1;
    // True when a value may wait for send_commands(), and the place in
    // values_ where it starts.
    bool values_wait_ = false;
    std::size_t next_value_ = 0;
};

} // namespace rakit::audio
