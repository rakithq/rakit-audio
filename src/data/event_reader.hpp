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
#include "data/music_reader.hpp"
#include "data/param_reader.hpp"
#include "data/sound_keys.hpp"
#include "data/toml.hpp"
#include "rakit_audio.h"

#include <cstdint>
#include <expected>
#include <string_view>

namespace rakit::audio::data {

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
    // `point_count` items of ParamDefinitions::points from `first_point`.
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
    // ParamDefinitions::params from `first_param`, in file order.
    std::uint32_t first_param = 0;
    std::uint32_t param_count = 0;
    // The curves of the event: `curve_count` items of
    // ParamDefinitions::curves from `first_curve`, in file order.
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

// The events of an event file, with their variants, parameters and curves, and
// its pieces of music.
struct EventFileDefinition : ParamDefinitions {
    EventFileDefinition(const HostAllocator& allocator, rkau_memory_tag tag) noexcept
        : ParamDefinitions(allocator, tag), events(allocator, tag), variants(allocator, tag),
          sets(allocator, tag), music(allocator, tag) {}

    Array<EventDefinition> events;
    Array<SoundDefinition> variants;
    Array<SoundSetDefinition> sets;
    MusicDefinitions music;
};

// Reads the [events.NAME] and the [music.NAME] tables of an event file into
// `out`, in file order.
// It gives each warning and error to `sink`, and continues after an error, so
// that the author sees all problems at once. Gives Error::invalid_file when
// it found an error, and Error::out_of_memory.
[[nodiscard]] std::expected<void, Error> read_event_file(const TomlValue& root,
                                                         const DiagnosticSink& sink,
                                                         EventFileDefinition& out) noexcept;

} // namespace rakit::audio::data
