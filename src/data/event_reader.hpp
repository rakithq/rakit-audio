// The event reader of the data module: the TOML values of an event file in,
// event definitions and diagnostics out.
#pragma once

#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "data/toml.hpp"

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

// One event of an event file. The text points into the TOML document.
struct EventDefinition {
    std::string_view name;
    // Where the name of the event is.
    SourcePosition position;
    // The path of the sound as the file gives it.
    std::string_view sound;
    SourcePosition sound_position;
    LoadMode load = LoadMode::compressed;
    // The sound starts again at its end, until a stop.
    bool loop = false;
};

// Reads the [events.NAME] tables of an event file into `out`, in file order.
// It gives each warning and error to `sink`, and continues after an error, so
// that the author sees all problems at once. Gives Error::invalid_file when
// it found an error, and Error::out_of_memory.
[[nodiscard]] std::expected<void, Error> read_event_file(const TomlValue& root,
                                                         const DiagnosticSink& sink,
                                                         Array<EventDefinition>& out) noexcept;

} // namespace rakit::audio::data
