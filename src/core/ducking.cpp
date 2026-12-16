#include "core/ducking.hpp"

#include "core/command_queue.hpp"
#include "core/decibels.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio {

void Ducking::step(std::span<const bool> playing, double seconds) noexcept {
    for (std::uint32_t index = 0; index < buses_.size(); ++index) {
        double reduction_db = 0.0;
        double moved_seconds = 0.0;
        for (DuckingRule& rule : rules_) {
            if (rule.ducked != index) {
                continue;
            }
            const double goal = playing[rule.when] ? 1.0 : 0.0;
            const double whole_seconds =
                playing[rule.when] ? rule.attack_seconds : rule.release_seconds;
            const double needed_seconds = std::abs(goal - rule.level) * whole_seconds;
            if (needed_seconds <= seconds) {
                rule.level = goal;
            } else {
                rule.level += std::copysign(seconds / whole_seconds, goal - rule.level);
            }
            reduction_db = std::max(reduction_db, rule.level * rule.amount_db);
            moved_seconds = std::max(moved_seconds, std::min(needed_seconds, seconds));
        }
        DuckedBus& bus = buses_[index];
        bus.gain = gain_of_db(-reduction_db);
        bus.ramp_frames = std::max(
            ramp_frames_, static_cast<std::uint32_t>(std::lround(moved_seconds * sample_rate_)));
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
