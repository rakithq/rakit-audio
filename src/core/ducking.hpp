// The ducking rules of the mix on the game thread
// (docs/adr/0014-reverb-sends-and-ducking.md): while a sound plays on the
// bus `when` of a rule, the bus `target` is quieter. Each update moves the
// rules and sends the new volumes to the bus graph.
#pragma once

#include "core/command_queue.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio {

// One ducking rule and its state.
struct DuckingRule {
    std::uint32_t when = 0;
    // The place of the target bus in the list of ducked buses.
    std::uint32_t ducked = 0;
    double amount_db = 0.0;
    // The time from no change to the full amount, and back.
    double attack_seconds = 0.0;
    double release_seconds = 0.0;
    // How much of the amount the rule gives now, from 0 to 1. It moves in a
    // straight line, so the volume moves in a straight line in dB.
    double level = 0.0;
};

// A bus that is the target of one or more rules.
struct DuckedBus {
    std::uint32_t bus = 0;
    // The volume from the rules, the time of the ramp to it, and the last
    // volume that went to the audio thread.
    float gain = 1.0F;
    double ramp_seconds = 0.0;
    float sent_gain = 1.0F;
};

class Ducking {
  public:
    Ducking() noexcept = default;
    // `ramp_frames` is the shortest ramp of a volume change.
    Ducking(std::span<DuckingRule> rules, std::span<DuckedBus> buses, double sample_rate,
            std::uint32_t ramp_frames) noexcept
        : rules_(rules), buses_(buses), sample_rate_(sample_rate), ramp_frames_(ramp_frames) {}

    // True when the mix has no rule: step() and send_commands() then do
    // nothing.
    [[nodiscard]] bool empty() const noexcept { return rules_.empty(); }

    // Moves the rules over `seconds` of game time, 100 ms at most. `playing`
    // tells for each bus index whether a sound plays on the bus or on a bus
    // below it. Of the rules with the same target, the one that makes it the
    // quietest counts.
    void step(std::span<const bool> playing, double seconds) noexcept;

    // Sets the volume of each bus from the levels of its rules, for a bus
    // graph that starts with gain_of() for each bus: send_commands() has
    // nothing to send.
    void start_from_levels() noexcept;

    // The volume from the rules for the bus with the index `bus`.
    [[nodiscard]] float gain_of(std::uint32_t bus) const noexcept;

    // Multiplies `gains`, one for each bus index, by the volumes of the
    // rules.
    void apply(std::span<float> gains) const noexcept;

    // Sends the volumes that changed to the audio thread, each with a ramp
    // over the time that its rules moved. Gives false when the queue is
    // full: the rest waits for the next call, which starts with it.
    bool send_commands(CommandQueue& commands) noexcept;

  private:
    std::span<DuckingRule> rules_;
    std::span<DuckedBus> buses_;
    double sample_rate_ = 1.0;
    std::uint32_t ramp_frames_ = 1;
    // The place in buses_ where send_commands() starts.
    std::size_t next_bus_ = 0;
};

} // namespace rakit::audio
