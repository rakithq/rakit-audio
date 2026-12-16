// The mix reader of the data module: the TOML values of a mix file in, the
// bus tree and diagnostics out.
#pragma once

#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/effects.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/reverb.hpp"
#include "data/toml.hpp"
#include "rakit_audio.h"

#include <cstdint>
#include <expected>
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

// The bus tree of a mix file.
struct MixDefinition {
    MixDefinition(const HostAllocator& allocator, rkau_memory_tag tag) noexcept
        : buses(allocator, tag), sends(allocator, tag), ducking(allocator, tag) {}

    // The master bus first, then each bus after its parent and after the
    // targets of its sends: by the most steps to the master bus, and in file
    // order for the same steps. With no sends, the steps are the levels of
    // the tree.
    Array<BusDefinition> buses;
    // The sends of all buses, in file order for each bus.
    Array<SendDefinition> sends;
    // The ducking rules, in file order.
    Array<DuckingDefinition> ducking;
    // The limiter of the master bus.
    bool has_limiter = false;
    LimiterSettings limiter;
};

// Reads the [bus.NAME] tables and the [[ducking]] rules of a mix file into `out`. `sample_rate` is
// the output rate, which limits the filter cutoffs. It gives each warning and error to `sink` and
// continues after an error, so that the author sees all problems at once. Gives Error::invalid_file
// when it found an error, and Error::out_of_memory.
[[nodiscard]] std::expected<void, Error> read_mix_file(const TomlValue& root, double sample_rate,
                                                       const DiagnosticSink& sink,
                                                       MixDefinition& out) noexcept;

} // namespace rakit::audio::data
