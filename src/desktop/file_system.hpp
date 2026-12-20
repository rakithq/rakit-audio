// A family file (the desktop helpers ADR in docs/adr): no library name and
// no library type in it.
#pragma once

#include "desktop/namespace.hpp"
#include "desktop/native_path.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>

// NOLINTNEXTLINE(modernize-concat-nested-namespaces): the name from the macro is already one name.
namespace RAKIT_DESKTOP_NAMESPACE {

// All bytes of a file, in memory from the C heap. Give the memory back with
// free_file().
struct FileData {
    const void* data = nullptr;
    std::size_t size = 0;
};

// Reads all bytes of the file at `path` (UTF-8, absolute or relative to the
// working directory).
[[nodiscard]] std::expected<FileData, FileError> read_file(std::string_view path) noexcept;

// Releases the memory of a file from read_file(). Null does nothing.
void free_file(const void* data) noexcept;

// The state of a file on the disk, to find a change.
struct FileStamp {
    bool exists = false;
    // The time of the last change, in the units of the operating system.
    // Compare it only for equality: a time after the year 2262 wraps around.
    std::int64_t time = 0;
    std::uint64_t size = 0;

    [[nodiscard]] bool operator==(const FileStamp&) const noexcept = default;
};

// The state of the file at `path` (UTF-8) now. A file that the operating
// system cannot find gives exists = false.
[[nodiscard]] FileStamp stamp_file(std::string_view path) noexcept;

} // namespace RAKIT_DESKTOP_NAMESPACE
