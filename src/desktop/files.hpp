// The part of the desktop file interface that the watch shares with it.
#pragma once

#include "desktop/file_system.hpp"
#include "rakit_audio_desktop.h"

#include <string_view>

namespace rakit::audio::desktop {

// The state now of the file that `files` reads for `path`. A file that the
// operating system cannot find gives exists = false.
[[nodiscard]] FileStamp stamp_desktop_file(const rkau_desktop_files* files,
                                           std::string_view path) noexcept;

} // namespace rakit::audio::desktop
