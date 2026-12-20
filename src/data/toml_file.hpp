// A TOML file from the host file interface, parsed.
#pragma once

#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/host_file.hpp"
#include "data/toml.hpp"
#include "rakit_audio.h"

#include <expected>
#include <string_view>
#include <utility>

namespace rakit::audio::data {

// Loads the file at `path` through `files` and parses it, with work memory
// tagged RKAU_MEMORY_TAG_TEMPORARY. The host releases the file before this
// returns. Gives Error::file_read when the host cannot give the file,
// Error::invalid_file for a TOML error, and Error::out_of_memory. The first
// two also go to `sink`: a TOML error with its place, a read error with
// line 0.
[[nodiscard]] inline std::expected<TomlDocument, Error>
load_toml_file(std::string_view path, const rkau_file_interface& files,
               const HostAllocator& allocator, const DiagnosticSink& sink) noexcept {
    std::expected<TomlDocument, TomlFailure> document = std::unexpected(TomlFailure{});
    {
        HostFile file(files);
        if (!file.load(path)) {
            sink.report(Severity::error, SourcePosition{.line = 0, .column = 0},
                        "the host cannot give the file");
            return std::unexpected(Error::file_read);
        }
        document = TomlDocument::parse(file.bytes(), allocator, RKAU_MEMORY_TAG_TEMPORARY);
    }
    if (!document) {
        if (document.error().error == Error::invalid_file) {
            sink.report(Severity::error, document.error().position,
                        document.error().message.view());
        }
        return std::unexpected(document.error().error);
    }
    return std::move(*document);
}

} // namespace rakit::audio::data
