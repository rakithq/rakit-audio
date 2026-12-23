// The music reader of the data module: the [music.NAME] tables of an event file
// in, definitions of pieces of music and diagnostics out.
#pragma once

#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/music_settings.hpp"
#include "data/param_reader.hpp"
#include "data/reader_support.hpp"
#include "data/sound_keys.hpp"
#include "data/toml.hpp"
#include "rakit_audio.h"

#include <cstdint>
#include <expected>
#include <string_view>

namespace rakit::audio::data {

// One layer of a section.
struct LayerDefinition {
    SoundDefinition sound;
    double volume_db = 0.0;
    // The curves: `curve_count` items of MusicDefinitions::curves from
    // `first_curve`, on the parameters of the piece.
    std::uint32_t first_curve = 0;
    std::uint32_t curve_count = 0;
};

// One section of a piece of music. The text points into the TOML document.
struct SectionDefinition {
    std::string_view name;
    // Where the name of the section is.
    SourcePosition position{};
    // The length and the tempo, which can be the one of the piece.
    std::uint32_t bars = 0;
    std::uint32_t beats_per_bar = default_beats_per_bar;
    double bpm = 0.0;
    // When the music can go to the section, its fade in, and its fade out when
    // the music leaves it before its end.
    ChangeAt change_at = ChangeAt::bar;
    double fade_in_seconds = 0.0;
    double fade_out_seconds = default_section_fade_seconds;
    // False when the section plays once. Then the section `next` of the piece
    // follows, or the music ends when it is empty.
    bool loop = true;
    std::string_view next;
    SourcePosition next_position{};
    // The layers: `layer_count` items of MusicDefinitions::layers from
    // `first_layer`, in file order.
    std::uint32_t first_layer = 0;
    std::uint32_t layer_count = 0;
};

// One piece of music. The text points into the TOML document.
struct PieceDefinition {
    std::string_view name;
    // Where the name of the piece is.
    SourcePosition position{};
    double bpm = 0.0;
    std::uint32_t beats_per_bar = default_beats_per_bar;
    double volume_db = 0.0;
    // The load mode of all layers.
    LoadMode load = LoadMode::stream;
    // The name of the bus, or empty for the master bus, and where the name is.
    std::string_view bus;
    SourcePosition bus_position{};
    // The parameters: `param_count` items of MusicDefinitions::params from
    // `first_param`, in file order.
    std::uint32_t first_param = 0;
    std::uint32_t param_count = 0;
    // The sections: `section_count` items of MusicDefinitions::sections from
    // `first_section`, in file order. The first one is the start section.
    std::uint32_t first_section = 0;
    std::uint32_t section_count = 0;
};

// The pieces of music of an event file, with all their sections, layers,
// parameters and curves.
struct MusicDefinitions : ParamDefinitions {
    MusicDefinitions(const HostAllocator& allocator, rkau_memory_tag tag) noexcept
        : ParamDefinitions(allocator, tag), pieces(allocator, tag), sections(allocator, tag),
          layers(allocator, tag) {}

    Array<PieceDefinition> pieces;
    Array<SectionDefinition> sections;
    Array<LayerDefinition> layers;
};

// Reads the `music` table of an event file into `out`, in file order. It gives
// each warning and error to `reporter`, and continues after an error. Only
// Error::out_of_memory fails.
[[nodiscard]] std::expected<void, Error> read_music(const TomlValue& table, MusicDefinitions& out,
                                                    Reporter& reporter) noexcept;

} // namespace rakit::audio::data
