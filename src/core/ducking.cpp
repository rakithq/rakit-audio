#include "core/ducking.hpp"

#include "core/command_queue.hpp"
#include "core/decibels.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio {

namespace {

// The most game time that one update moves a rule. The output needs the same
// time for its ramp, so after a frame that took long, the next update would
// find the output far behind the rule, and the volume would jump to it.
constexpr double longest_step_seconds = 0.1;

// Moves one rule over `seconds` of game time. Gives the time that it moved,
// which is shorter when it reaches its end.
double step_rule(DuckingRule& rule, bool playing, double seconds) noexcept {
    const double goal = playing ? 1.0 : 0.0;
    const double whole_seconds = playing ? rule.attack_seconds : rule.release_seconds;
    const double needed_seconds = std::abs(goal - rule.level) * whole_seconds;
    if (needed_seconds <= seconds) {
        rule.level = goal;
        return needed_seconds;
    }
    rule.level += std::copysign(seconds / whole_seconds, goal - rule.level);
    return seconds;
}

} // namespace

void Ducking::step(std::span<const bool> playing, double seconds) noexcept {
    const double step_seconds = std::min(seconds, longest_step_seconds);
    for (std::uint32_t index = 0; index < buses_.size(); ++index) {
        double old_db = 0.0;
        double new_db = 0.0;
        // The time of the fastest rule with the amount `new_db`, and of the
        // slowest rule of the bus.
        double fastest_seconds = 0.0;
        double slowest_seconds = 0.0;
        for (DuckingRule& rule : rules_) {
            if (rule.ducked != index) {
                continue;
            }
            old_db = std::max(old_db, rule.level * rule.amount_db);
            const double moved_seconds = step_rule(rule, playing[rule.when], step_seconds);
            const double rule_db = rule.level * rule.amount_db;
            if (rule_db > new_db) {
                new_db = rule_db;
                fastest_seconds = moved_seconds;
            } else if (rule_db == new_db) {
                fastest_seconds = std::min(fastest_seconds, moved_seconds);
            }
            slowest_seconds = std::max(slowest_seconds, moved_seconds);
        }
        DuckedBus& bus = buses_[index];
        // A change that still waits for the queue keeps its time.
        const double waiting_seconds = bus.gain == bus.sent_gain ? 0.0 : bus.ramp_seconds;
        bus.ramp_seconds = waiting_seconds + (new_db > old_db ? fastest_seconds : slowest_seconds);
        bus.gain = gain_of_db(-new_db);
    }
}

bool Ducking::send_commands(CommandQueue& commands) noexcept {
    for (std::size_t count = 0; count < buses_.size(); ++count) {
        DuckedBus& bus = buses_[next_bus_];
        if (bus.gain == bus.sent_gain) {
            next_bus_ = (next_bus_ + 1) % buses_.size();
            continue;
        }
        if (!commands.push(Command{
                .type = CommandType::set_bus_ducking,
                .voice = 0,
                .start_number = 0,
                .start = VoiceStart(),
                .fade_frames = std::max(ramp_frames_, static_cast<std::uint32_t>(std::lround(
                                                          bus.ramp_seconds * sample_rate_))),
                .graph = nullptr,
                .bus = bus.bus,
                .paused = false,
                .ducking_gain = bus.gain,
            })) {
            return false;
        }
        bus.sent_gain = bus.gain;
        next_bus_ = (next_bus_ + 1) % buses_.size();
    }
    return true;
}

} // namespace rakit::audio
