// A family file (the desktop helpers ADR in docs/adr): no library name and
// no library type in it.
#pragma once

#include "desktop/namespace.hpp"

#include <cstdint>
#include <cstdio>
#include <string_view>

// NOLINTNEXTLINE(modernize-concat-nested-namespaces): the name from the macro is already one name.
namespace RAKIT_DESKTOP_NAMESPACE {

// Why a file operation of the desktop code failed.
enum class FileError : std::uint8_t {
    // The path is empty, has a zero byte, or is not valid UTF-8 on Windows.
    invalid_path,
    // The C heap has no memory.
    out_of_memory,
    // The operating system cannot open or read the file.
    read_failed,
};

// A path as the file functions of the operating system take it: UTF-16 on
// Windows, UTF-8 with a terminating zero elsewhere.
class NativePath {
  public:
    // `path` is UTF-8, absolute or relative to the working directory. The
    // name gets its memory from the C heap.
    explicit NativePath(std::string_view path) noexcept;
    ~NativePath();
    NativePath(const NativePath&) = delete;
    NativePath& operator=(const NativePath&) = delete;
    NativePath(NativePath&&) = delete;
    NativePath& operator=(NativePath&&) = delete;

    // Null when the path is not valid or there is no memory: error() tells
    // why.
#ifdef _WIN32
    [[nodiscard]] const wchar_t* get() const noexcept { return name_; }
#else
    [[nodiscard]] const char* get() const noexcept { return name_; }
#endif
    // Why get() is null: FileError::invalid_path or FileError::out_of_memory.
    [[nodiscard]] FileError error() const noexcept { return error_; }

  private:
#ifdef _WIN32
    wchar_t* name_ = nullptr;
#else
    char* name_ = nullptr;
#endif
    FileError error_ = FileError::invalid_path;
};

// Opens a file for binary read. Gives null when the path is not valid or the
// operating system cannot open the file.
[[nodiscard]] std::FILE* open_for_read(const NativePath& name) noexcept;

// Opens a file for binary write, in place of an earlier file. Gives null when
// the path is not valid or the operating system cannot open the file.
[[nodiscard]] std::FILE* open_for_write(const NativePath& name) noexcept;

} // namespace RAKIT_DESKTOP_NAMESPACE
