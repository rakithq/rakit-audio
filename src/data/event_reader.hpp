// The event reader of the data module: the TOML values of an event file in,
// event definitions and diagnostics out.
#pragma once

#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "data/toml.hpp"

#include <expected>
#include <string_view>

namespace rakit::audio::data {

// One event of an event file. The text points into the TOML document.
struct EventDefinition {
    std::string_view name;
    // Where the name of the event is.
    SourcePosition position;
    // The path of the sound as the file gives it.
    std::string_view sound;
    SourcePosition sound_position;
};

// Reads the [events.NAME] tables of an event file into `out`, in file order.
// It gives each warning and error to `sink`, and continues after an error, so
// that the author sees all problems at once. Gives Error::invalid_file when
// it found an error, and Error::out_of_memory.
[[nodiscard]] std::expected<void, Error> read_event_file(const TomlValue& root,
                                                         const DiagnosticSink& sink,
                                                         Array<EventDefinition>& out) noexcept;

} // namespace rakit::audio::data
