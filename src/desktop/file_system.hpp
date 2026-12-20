// The part of the desktop file interface that the watch shares with it.
#pragma once

#include "rakit_audio_desktop.h"

#include <cstdint>
#include <string_view>

namespace rakit::audio::desktop {

// The state of a file on the disk, to find a change.
struct FileStamp {
    bool exists = false;
    // The time of the last change, in the units of the operating system.
    std::int64_t time = 0;
    std::uint64_t size = 0;

    [[nodiscard]] bool operator==(const FileStamp&) const noexcept = default;
};

// The state now of the file that `files` reads for `path`. A file that the
// operating system cannot find gives exists = false.
[[nodiscard]] FileStamp stamp_file(const rkau_desktop_files* files, std::string_view path) noexcept;

} // namespace rakit::audio::desktop
