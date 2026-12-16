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

// The amount of the rule at its level, in dB.
double reduction_of(const DuckingRule& rule) noexcept {
    return rule.level * rule.amount_db;
}

// Moves one rule over `seconds` of game time.
void step_rule(DuckingRule& rule, bool playing, double seconds) noexcept {
    // The output went on with its ramp in this time.
    if (rule.ramp_seconds <= seconds) {
        rule.heard_level = rule.level;
        rule.ramp_seconds = 0.0;
    } else {
        rule.heard_level += (rule.level - rule.heard_level) * seconds / rule.ramp_seconds;
        rule.ramp_seconds -= seconds;
    }
    if (playing != rule.playing) {
        // After a long update, the output is not yet at the level.
        rule.playing = playing;
        rule.level = rule.heard_level;
        rule.ramp_seconds = 0.0;
    }
    const double goal = playing ? 1.0 : 0.0;
    const double whole_seconds = playing ? rule.attack_seconds : rule.release_seconds;
    const double needed_seconds = std::abs(goal - rule.level) * whole_seconds;
    if (needed_seconds <= seconds) {
        rule.level = goal;
        rule.ramp_seconds += needed_seconds;
    } else {
        rule.level += std::copysign(seconds / whole_seconds, goal - rule.level);
        rule.ramp_seconds += seconds;
    }
}

} // namespace

void Ducking::step(std::span<const bool> playing, double seconds) noexcept {
    for (std::uint32_t index = 0; index < buses_.size(); ++index) {
        // The rules that set the volume before and after this step.
        const DuckingRule* old_rule = nullptr;
        const DuckingRule* new_rule = nullptr;
        double old_db = 0.0;
        double new_db = 0.0;
        for (DuckingRule& rule : rules_) {
            if (rule.ducked != index) {
                continue;
            }
            if (old_rule == nullptr || reduction_of(rule) > old_db) {
                old_rule = &rule;
                old_db = reduction_of(rule);
            }
            step_rule(rule, playing[rule.when], seconds);
            if (new_rule == nullptr || reduction_of(rule) > new_db) {
                new_rule = &rule;
                new_db = reduction_of(rule);
            }
        }
        if (new_rule == nullptr) {
            continue;
        }
        // A louder bus follows the rule that lets it go, a quieter one the
        // rule that takes it.
        const double ramp_seconds = (new_db < old_db ? old_rule : new_rule)->ramp_seconds;
        DuckedBus& bus = buses_[index];
        bus.gain = gain_of_db(-new_db);
        bus.ramp_frames = std::max(
            ramp_frames_, static_cast<std::uint32_t>(std::lround(ramp_seconds * sample_rate_)));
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
                .fade_frames = bus.ramp_frames,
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
