// The keys that sound events and pieces of music share: the paths of their
// sounds, the load mode and the bus.
#pragma once

#include "core/diagnostics.hpp"
#include "data/reader_support.hpp"
#include "data/toml.hpp"

#include <cstdint>
#include <string_view>

namespace rakit::audio::data {

// How sounds keep their samples (GLOSSARY.md, load mode).
enum class LoadMode : std::uint8_t {
    // The file stays in memory and decodes while it plays.
    compressed,
    // The file decodes at load.
    decoded,
    // The file comes in blocks from the host while it plays.
    stream,
};

// The path of one sound as the file gives it: a variant of an event or a layer
// of the music. The text points into the TOML document.
struct SoundDefinition {
    std::string_view path;
    SourcePosition position{};
};

// Reads the key `load` into `mode`, or gives an error.
void read_load(const TomlValue& load, LoadMode& mode, Reporter& reporter) noexcept;

// Reads the bus name of an `owner` ("event" or "music") and its place. The
// context finds the bus when it knows the mix.
void read_bus(const TomlValue& bus, std::string_view owner, std::string_view& name,
              SourcePosition& position, Reporter& reporter) noexcept;

} // namespace rakit::audio::data
