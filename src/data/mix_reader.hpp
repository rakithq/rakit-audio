// The mix reader of the data module: the TOML values of a mix file in, the
// bus tree and diagnostics out.
#pragma once

#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/effects.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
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
// The name of the root bus, which each mix has.
constexpr std::string_view master_bus_name = "master";

// One bus of a mix file. The name points into the TOML document.
struct BusDefinition {
    // The value of `parent` for the master bus.
    static constexpr std::uint32_t no_parent = 0xFFFFFFFFU;

    std::string_view name;
    // Where the name of the bus is. Line 0 for a master bus that the file
    // does not name.
    SourcePosition position{};
    // The index of the parent bus in MixDefinition::buses, always lower
    // than the index of this bus.
    std::uint32_t parent = no_parent;
    double volume_db = 0.0;
    // The cutoffs of the filters, or 0 for no filter.
    double low_pass_hz = 0.0;
    double high_pass_hz = 0.0;
};

// The bus tree of a mix file.
struct MixDefinition {
    MixDefinition(const HostAllocator& allocator, rkau_memory_tag tag) noexcept
        : buses(allocator, tag) {}

    // The master bus first, then each bus after its parent: by level, and
    // in file order on each level.
    Array<BusDefinition> buses;
    // The limiter of the master bus.
    bool has_limiter = false;
    LimiterSettings limiter;
};

// Reads the [bus.NAME] tables of a mix file into `out`. `sample_rate` is the
// output rate, which limits the filter cutoffs. It gives each warning and
// error to `sink` and continues after an error, so that the author sees all
// problems at once. Gives Error::invalid_file when it found an error, and
// Error::out_of_memory.
[[nodiscard]] std::expected<void, Error> read_mix_file(const TomlValue& root, double sample_rate,
                                                       const DiagnosticSink& sink,
                                                       MixDefinition& out) noexcept;

} // namespace rakit::audio::data
