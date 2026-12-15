// The event reader of the data module: the TOML values of an event file in,
// event definitions and diagnostics out.
#pragma once

#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/event_settings.hpp"
#include "core/host_allocator.hpp"
#include "data/toml.hpp"
#include "rakit_audio.h"

#include <cstdint>
#include <expected>
#include <string_view>

namespace rakit::audio::data {

// How the sounds of an event keep their samples (GLOSSARY.md, load mode).
enum class LoadMode : std::uint8_t {
    // The file stays in memory and decodes while it plays.
    compressed,
    // The file decodes at load.
    decoded,
    // The file comes in blocks from the host while it plays.
    stream,
};

// The path of one variant as the file gives it. The text points into the
// TOML document.
struct VariantDefinition {
    std::string_view path;
    SourcePosition position{};
};

// One event of an event file. The text points into the TOML document.
struct EventDefinition {
    std::string_view name;
    // Where the name of the event is.
    SourcePosition position{};
    // The variants of the event: `variant_count` items of
    // EventFileDefinition::variants from `first_variant`, in file order.
    std::uint32_t first_variant = 0;
    std::uint32_t variant_count = 0;
    EventSettings settings;
    // The load mode of all sounds of the event.
    LoadMode load = LoadMode::compressed;
    // The name of the bus of the event, or empty for the master bus, and
    // where the name is.
    std::string_view bus;
    SourcePosition bus_position{};
};

// The events of an event file and the variants of all its events.
struct EventFileDefinition {
    EventFileDefinition(const HostAllocator& allocator, rkau_memory_tag tag) noexcept
        : events(allocator, tag), variants(allocator, tag) {}

    Array<EventDefinition> events;
    Array<VariantDefinition> variants;
};

// Reads the [events.NAME] tables of an event file into `out`, in file order.
// It gives each warning and error to `sink`, and continues after an error, so
// that the author sees all problems at once. Gives Error::invalid_file when
// it found an error, and Error::out_of_memory.
[[nodiscard]] std::expected<void, Error> read_event_file(const TomlValue& root,
                                                         const DiagnosticSink& sink,
                                                         EventFileDefinition& out) noexcept;

} // namespace rakit::audio::data
