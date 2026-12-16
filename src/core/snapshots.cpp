#include "core/snapshots.hpp"

#include "core/bus_value.hpp"
#include "core/command_queue.hpp"
#include "core/level_step.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio {
namespace {

bool is_cutoff(BusValue kind) noexcept {
    return kind == BusValue::low_pass || kind == BusValue::high_pass;
}

double from_fade_scale(BusValue kind, double value) noexcept {
    return is_cutoff(kind) ? std::exp2(value) : value;
}

} // namespace

double to_fade_scale(BusValue kind, double value) noexcept {
    return is_cutoff(kind) ? std::log2(value) : value;
}

bool Snapshots::step_fades(double seconds) noexcept {
    const double step_seconds = std::min(seconds, longest_step_seconds);
    bool moves = false;
    for (Snapshot& snapshot : snapshots_) {
        snapshot.moved_seconds = 0.0;
        if (snapshot.amount != (snapshot.active ? 1.0 : 0.0)) {
            moves = true;
            snapshot.moved_seconds =
                step_level(snapshot.amount, snapshot.active, snapshot.fade_seconds, step_seconds);
        }
    }
    return moves;
}

void Snapshots::step(double seconds) noexcept {
    if (!step_fades(seconds)) {
        return;
    }
    blend();
    values_wait_ = true;
}

void Snapshots::start_from_amounts() noexcept {
    blend();
    for (BlendedValue& value : values_) {
        value.sent_value = value.value;
    }
}

void Snapshots::blend() noexcept {
    for (BlendedValue& value : values_) {
        value.blend = value.fade_base;
        value.moved_seconds = 0.0;
        value.changed = false;
    }
    for (const Snapshot& snapshot : snapshots_) {
        for (const SnapshotValue& set : snapshot.values) {
            BlendedValue& value = values_[set.place];
            value.moved_seconds = std::max(value.moved_seconds, snapshot.moved_seconds);
            if (snapshot.amount > 0.0) {
                value.blend = std::lerp(value.blend, set.value, snapshot.amount);
                value.changed = true;
            }
        }
    }
    for (BlendedValue& value : values_) {
        // A change that still waits for the queue keeps its time.
        const double waiting_seconds = value.value == value.sent_value ? 0.0 : value.ramp_seconds;
        value.ramp_seconds = waiting_seconds + value.moved_seconds;
        // With no effect, the exact value of the mix file.
        value.value = value.changed ? from_fade_scale(value.kind, value.blend) : value.base;
    }
}

void Snapshots::set_volumes(std::span<float> gains) const noexcept {
    for (const BlendedValue& value : values_) {
        if (value.kind == BusValue::volume) {
            gains[value.bus] = static_cast<float>(value.value);
        }
    }
}

bool Snapshots::send_commands(CommandQueue& commands) noexcept {
    for (std::size_t count = 0; values_wait_ && count < values_.size(); ++count) {
        BlendedValue& value = values_[next_value_];
        if (value.value != value.sent_value) {
            if (!commands.push(Command{
                    .type = CommandType::set_bus_value,
                    .voice = 0,
                    .start_number = 0,
                    .start = VoiceStart(),
                    .fade_frames = std::max(ramp_frames_, static_cast<std::uint32_t>(std::lround(
                                                              value.ramp_seconds * sample_rate_))),
                    .graph = nullptr,
                    .bus = value.bus,
                    .paused = false,
                    .ducking_gain = 1.0F,
                    .value_kind = value.kind,
                    .value = value.value,
                })) {
                return false;
            }
            value.sent_value = value.value;
        }
        next_value_ = (next_value_ + 1) % values_.size();
    }
    values_wait_ = false;
    return true;
}

} // namespace rakit::audio
