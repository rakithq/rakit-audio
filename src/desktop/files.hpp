// The part of the desktop file interface that the watch and the streams share
// with it: the paths with the root folder, and the results of file errors.
#pragma once

#include "desktop/file_system.hpp"
#include "desktop/native_path.hpp"
#include "desktop/stream_file.hpp"
#include "rakit_audio.h"
#include "rakit_audio_desktop.h"

#include <expected>
#include <string_view>

namespace rakit::audio::desktop {

// The result of the C API for an error of a file.
[[nodiscard]] rkau_result to_result(FileError error) noexcept;

// The state now of the file that `files` reads for `path`. A file that the
// operating system cannot find gives exists = false.
[[nodiscard]] FileStamp stamp_desktop_file(const rkau_desktop_files* files,
                                           std::string_view path) noexcept;

// Opens the file that `files` reads for `path`, to read it block by block.
// Delete the file to close it.
[[nodiscard]] std::expected<StreamFile*, FileError>
open_desktop_file(const rkau_desktop_files* files, std::string_view path) noexcept;

} // namespace rakit::audio::desktop
