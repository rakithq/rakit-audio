#include "core/ducking.hpp"

#include "core/command_queue.hpp"
#include "core/decibels.hpp"
#include "core/level_step.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio {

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
            const bool plays = playing[rule.when];
            const double moved_seconds =
                step_level(rule.level, plays, plays ? rule.attack_seconds : rule.release_seconds,
                           step_seconds);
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

void Ducking::start_from_levels() noexcept {
    for (std::uint32_t index = 0; index < buses_.size(); ++index) {
        double amount_db = 0.0;
        for (const DuckingRule& rule : rules_) {
            if (rule.ducked == index) {
                amount_db = std::max(amount_db, rule.level * rule.amount_db);
            }
        }
        buses_[index].gain = gain_of_db(-amount_db);
        buses_[index].sent_gain = buses_[index].gain;
    }
}

float Ducking::gain_of(std::uint32_t bus) const noexcept {
    const auto found = std::ranges::find(buses_, bus, &DuckedBus::bus);
    return found == buses_.end() ? 1.0F : found->gain;
}

void Ducking::apply(std::span<float> gains) const noexcept {
    for (const DuckedBus& bus : buses_) {
        gains[bus.bus] *= bus.gain;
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
