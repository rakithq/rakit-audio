// The event reader of the data module: the TOML values of an event file in,
// event definitions and diagnostics out.
#pragma once

#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/event_settings.hpp"
#include "core/host_allocator.hpp"
#include "core/panner.hpp"
#include "core/parameters.hpp"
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

// One name of a named parameter. The text points into the TOML document.
struct ValueDefinition {
    std::string_view name;
    SourcePosition position{};
};

// One game parameter of an event. The text points into the TOML document.
struct ParamDefinition {
    std::string_view name;
    SourcePosition position{};
    ParamKind kind = ParamKind::number;
    // The range of a number parameter.
    double min = 0.0;
    double max = 0.0;
    // The value when the game sets none: a number, or the index of a name.
    double default_value = 0.0;
    // The time in seconds that a change across the full range takes.
    double smoothing_seconds = 0.0;
    // The names of a named parameter: `value_count` items of
    // EventFileDefinition::values from `first_value`, in file order.
    std::uint32_t first_value = 0;
    std::uint32_t value_count = 0;
};

// One curve of an event. The text points into the TOML document.
struct CurveDefinition {
    // The index of the parameter in the parameters of the event.
    std::uint32_t param = 0;
    CurveTarget target = CurveTarget::volume_db;
    // The points: `point_count` items of EventFileDefinition::points from
    // `first_point`, with x going up.
    std::uint32_t first_point = 0;
    std::uint32_t point_count = 0;
    // Where the curve table is.
    SourcePosition position{};
};

// The sound set of one value of the named parameter of an event.
struct SoundSetDefinition {
    // The index of the value in the values of the parameter.
    std::uint32_t value = 0;
    // The variants: `variant_count` items of EventFileDefinition::variants
    // from `first_variant`, in file order.
    std::uint32_t first_variant = 0;
    std::uint32_t variant_count = 0;
};

// The 3D settings of an event (the table `spatial`).
struct SpatialDefinition {
    // The event has the table: it is a 3D event.
    bool enabled = false;
    AttenuationKind attenuation = AttenuationKind::inverse;
    double min_distance = 1.0;
    double max_distance = 100.0;
    // The points of AttenuationKind::points (x = distance, y = dB):
    // `point_count` items of EventFileDefinition::points from `first_point`.
    std::uint32_t first_point = 0;
    std::uint32_t point_count = 0;
    double doppler = 1.0;
    Cone cone;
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
    // The parameters of the event: `param_count` items of
    // EventFileDefinition::params from `first_param`, in file order.
    std::uint32_t first_param = 0;
    std::uint32_t param_count = 0;
    // The curves of the event: `curve_count` items of
    // EventFileDefinition::curves from `first_curve`, in file order.
    std::uint32_t first_curve = 0;
    std::uint32_t curve_count = 0;
    // The index of the named parameter that picks the sound set, and the
    // sound sets: `set_count` items of EventFileDefinition::sets from
    // `first_set`, in file order.
    std::uint32_t set_param = 0;
    std::uint32_t first_set = 0;
    std::uint32_t set_count = 0;
    SpatialDefinition spatial;
};

// The events of an event file and the variants of all its events.
struct EventFileDefinition {
    EventFileDefinition(const HostAllocator& allocator, rkau_memory_tag tag) noexcept
        : events(allocator, tag), variants(allocator, tag), params(allocator, tag),
          values(allocator, tag), curves(allocator, tag), points(allocator, tag),
          sets(allocator, tag) {}

    Array<EventDefinition> events;
    Array<VariantDefinition> variants;
    Array<ParamDefinition> params;
    Array<ValueDefinition> values;
    Array<CurveDefinition> curves;
    Array<CurvePoint> points;
    Array<SoundSetDefinition> sets;
};

// Reads the [events.NAME] tables of an event file into `out`, in file order.
// It gives each warning and error to `sink`, and continues after an error, so
// that the author sees all problems at once. Gives Error::invalid_file when
// it found an error, and Error::out_of_memory.
[[nodiscard]] std::expected<void, Error> read_event_file(const TomlValue& root,
                                                         const DiagnosticSink& sink,
                                                         EventFileDefinition& out) noexcept;

} // namespace rakit::audio::data
