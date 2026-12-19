// The mix reader of the data module: the TOML values of a mix file in, the
// bus tree and diagnostics out.
#pragma once

#include "core/array.hpp"
#include "core/bus_value.hpp"
#include "core/diagnostics.hpp"
#include "core/effects.hpp"
#include "core/error.hpp"
#include "core/event_settings.hpp"
#include "core/host_allocator.hpp"
#include "core/plugins.hpp"
#include "core/reverb.hpp"
#include "data/toml.hpp"
#include "rakit_audio.h"

#include <array>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio::data {

// The most buses of a mix, the master bus included.
constexpr std::uint32_t max_buses = 256;
// The most levels of the bus tree: the master bus and 15 levels below it.
constexpr std::uint32_t max_bus_depth = 16;
// The most ducking rules of a mix.
constexpr std::uint32_t max_ducking_rules = 64;
constexpr double default_attack_ms = 100.0;
constexpr double default_release_ms = 500.0;
// The most effects of a bus.
constexpr std::uint32_t max_bus_effects = 8;
// The most snapshots of a mix.
constexpr std::uint32_t max_snapshots = 64;
constexpr double default_fade_ms = 500.0;
// The name of the root bus, which each mix has.
constexpr std::string_view master_bus_name = "master";

// A send of a bus: a part of its signal that also goes to another bus.
struct SendDefinition {
    // The index of the target bus in MixDefinition::buses, always lower than
    // the index of the bus that sends.
    std::uint32_t target = 0;
    double level_db = 0.0;
    // Where the name of the target bus is.
    SourcePosition position{};
};

// An effect plug-in on a bus, a table [[bus.NAME.effects]].
struct EffectDefinition {
    // The index of the effect plug-in in the effect types of the context.
    std::uint32_t type = 0;
    // A value for each setting of the plug-in, in the order of its settings.
    std::array<float, max_effect_settings> settings{};
    // Where the table is.
    SourcePosition position{};
};

// One bus of a mix file. The name points into the TOML document.
struct BusDefinition {
    // No bus: the parent of the master bus, and a name that no bus has.
    static constexpr std::uint32_t no_bus = 0xFFFFFFFFU;

    std::string_view name;
    // Where the name of the bus is. Line 0 for a master bus that the file
    // does not name.
    SourcePosition position{};
    // The index of the parent bus in MixDefinition::buses, always lower
    // than the index of this bus.
    std::uint32_t parent = no_bus;
    double volume_db = 0.0;
    // The cutoffs of the filters, or 0 for no filter.
    double low_pass_hz = 0.0;
    double high_pass_hz = 0.0;
    // The sends of the bus: `send_count` items of MixDefinition::sends from
    // `first_send`.
    std::uint32_t first_send = 0;
    std::uint32_t send_count = 0;
    bool has_reverb = false;
    ReverbSettings reverb{};
    // The effects of the bus, in file order: `effect_count` items of
    // MixDefinition::effects from `first_effect`.
    std::uint32_t first_effect = 0;
    std::uint32_t effect_count = 0;
};

// A ducking rule: while the bus `when` plays, the bus `target` is quieter.
struct DuckingDefinition {
    // Indexes in MixDefinition::buses.
    std::uint32_t when = 0;
    std::uint32_t target = 0;
    // How much quieter, in dB: 0 or more.
    double amount_db = 0.0;
    // The time from no change to the full amount, and back.
    double attack_ms = default_attack_ms;
    double release_ms = default_release_ms;
};

// A value that a snapshot sets on a bus.
struct SnapshotValueDefinition {
    // The index of the bus in MixDefinition::buses.
    std::uint32_t bus = 0;
    BusValue kind = BusValue::volume;
    // In the unit of the key of the bus: dB, Hz, seconds or a part.
    double value = 0.0;
};

// A snapshot: values of buses that apply while the game has it active. The
// name points into the TOML document.
struct SnapshotDefinition {
    std::string_view name;
    // The time from no effect to the full one, and back.
    double fade_ms = default_fade_ms;
    std::uint32_t priority = default_priority;
    // The values of the snapshot: `value_count` entries of
    // MixDefinition::snapshot_values from `first_value` on, each one for
    // another value of a bus.
    std::uint32_t first_value = 0;
    std::uint32_t value_count = 0;
};

// The bus tree of a mix file.
struct MixDefinition {
    MixDefinition(const HostAllocator& allocator, rkau_memory_tag tag) noexcept
        : buses(allocator, tag), sends(allocator, tag), effects(allocator, tag),
          ducking(allocator, tag), snapshots(allocator, tag), snapshot_values(allocator, tag) {}

    // The master bus first, then each bus after its parent and after the
    // targets of its sends: by the most steps to the master bus, and in file
    // order for the same steps. With no sends, the steps are the levels of
    // the tree.
    Array<BusDefinition> buses;
    // The sends of all buses, in file order for each bus.
    Array<SendDefinition> sends;
    // The effects of all buses, in file order for each bus.
    Array<EffectDefinition> effects;
    // The ducking rules, in file order.
    Array<DuckingDefinition> ducking;
    // The snapshots in the order in which they apply: by rising priority,
    // and in file order for the same priority. A later one sets its values
    // over an earlier one.
    Array<SnapshotDefinition> snapshots;
    Array<SnapshotValueDefinition> snapshot_values;
    // The limiter of the master bus.
    bool has_limiter = false;
    LimiterSettings limiter;
};

// Reads the [bus.NAME] tables, the [[ducking]] rules and the [snapshot.NAME]
// tables of a mix file into `out`. `sample_rate` is the output rate, which
// limits the filter cutoffs. `effect_types` are the effect plug-ins that the
// tables [[bus.NAME.effects]] can use. It gives each warning and error to `sink` and
// continues after an error, so that the author sees all problems at once.
// Gives Error::invalid_file when it found an error, and
// Error::out_of_memory.
[[nodiscard]] std::expected<void, Error> read_mix_file(const TomlValue& root, double sample_rate,
                                                       std::span<EffectType* const> effect_types,
                                                       const DiagnosticSink& sink,
                                                       MixDefinition& out) noexcept;

} // namespace rakit::audio::data
