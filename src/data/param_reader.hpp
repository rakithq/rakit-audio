// The keys `params` and `curves` of an event file: tables in, definitions of
// game parameters and curves out
// (docs/adr/0012-game-parameters-curves-and-sound-sets.md).
#pragma once

#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/parameters.hpp"
#include "data/reader_support.hpp"
#include "data/toml.hpp"
#include "rakit_audio.h"

#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio::data {

// One name of a named parameter. The text points into the TOML document.
struct ValueDefinition {
    std::string_view name;
    SourcePosition position{};
};

// One game parameter. The text points into the TOML document.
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
    // ParamDefinitions::values from `first_value`, in file order.
    std::uint32_t first_value = 0;
    std::uint32_t value_count = 0;
};

// One curve. The text points into the TOML document.
struct CurveDefinition {
    // The index of the parameter in the parameters of its event or piece of
    // music.
    std::uint32_t param = 0;
    CurveTarget target = CurveTarget::volume_db;
    // The points: `point_count` items of ParamDefinitions::points from
    // `first_point`, with x going up.
    std::uint32_t first_point = 0;
    std::uint32_t point_count = 0;
    // Where the curve table is.
    SourcePosition position{};
};

// The parameters and the curves of all events of a file, or of all its pieces of
// music, and the lists that they share.
struct ParamDefinitions {
    ParamDefinitions(const HostAllocator& allocator, rkau_memory_tag tag) noexcept
        : params(allocator, tag), values(allocator, tag), curves(allocator, tag),
          points(allocator, tag) {}

    Array<ParamDefinition> params;
    Array<ValueDefinition> values;
    Array<CurveDefinition> curves;
    // The points of the curves, and of the attenuation of 3D events.
    Array<CurvePoint> points;
};

// What has the parameters: a sound event, or a piece of music. A piece has only
// number parameters, and the curves are the ones of a layer, which change its
// volume.
enum class ParamOwner : std::uint8_t {
    event,
    music,
};

// Reads the table `params` of an `owner`, at most max_event_params parameters,
// into the list of `lists`: `count` items from `first`.
[[nodiscard]] std::expected<void, Error> read_params(const TomlValue& table, ParamOwner owner,
                                                     std::uint32_t& first, std::uint32_t& count,
                                                     ParamDefinitions& lists,
                                                     Reporter& reporter) noexcept;

// Reads the key `curves` of an event, or of a layer of a piece of music, a list
// of tables, into the list of `lists`: `count` items from `first`. `params` are the parameters that
// the curves can name.
[[nodiscard]] std::expected<void, Error> read_curves(const TomlValue& list, ParamOwner owner,
                                                     std::span<const ParamDefinition> params,
                                                     std::uint32_t& first, std::uint32_t& count,
                                                     ParamDefinitions& lists,
                                                     Reporter& reporter) noexcept;

// The index in `params` of the one that `key` names, or max_event_params when
// `key` names none.
[[nodiscard]] std::uint32_t find_param(const TomlValue& key,
                                       std::span<const ParamDefinition> params) noexcept;

} // namespace rakit::audio::data
