#pragma once

#include "rakit_audio.h"

#include <cstdio>
#include <string_view>

namespace rakit::audio::desktop {

// A path as the file functions of the operating system take it: UTF-16 on
// Windows, UTF-8 with a terminating zero elsewhere. result() tells why the
// path is empty.
class NativePath {
  public:
    // The name gets its memory from the C heap.
    explicit NativePath(std::string_view path) noexcept;
    ~NativePath();
    NativePath(const NativePath&) = delete;
    NativePath& operator=(const NativePath&) = delete;
    NativePath(NativePath&&) = delete;
    NativePath& operator=(NativePath&&) = delete;

#ifdef _WIN32
    [[nodiscard]] const wchar_t* get() const noexcept { return name_; }
#else
    [[nodiscard]] const char* get() const noexcept { return name_; }
#endif
    // RKAU_OK, or why the path is empty: RKAU_ERROR_INVALID_ARGUMENT or
    // RKAU_ERROR_OUT_OF_MEMORY.
    [[nodiscard]] rkau_result result() const noexcept { return result_; }

  private:
#ifdef _WIN32
    wchar_t* name_ = nullptr;
#else
    char* name_ = nullptr;
#endif
    rkau_result result_ = RKAU_OK;
};

// Opens a file for binary read. Gives null when the path is empty or the
// operating system cannot open the file.
std::FILE* open_for_read(const NativePath& name) noexcept;

// Opens a file for binary write, in place of an earlier file. Gives null when
// the path is empty or the operating system cannot open the file.
std::FILE* open_for_write(const NativePath& name) noexcept;

} // namespace rakit::audio::desktop
