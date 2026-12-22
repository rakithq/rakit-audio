// A family file (the desktop helpers ADR in docs/adr): no library name and
// no library type in it.
#include "desktop/native_path.hpp"

#include "desktop/namespace.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstddef>
#include <limits>
#endif

namespace RAKIT_DESKTOP_NAMESPACE {

NativePath::NativePath(std::string_view path) noexcept {
    // A zero byte in the path would end the name early, so another file
    // could open.
    if (path.empty() || path.contains('\0')) {
        return;
    }
#ifdef _WIN32
    // The narrow C functions of Windows use the code page of the system,
    // not UTF-8, so change the path to UTF-16.
    if (path.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return;
    }
    const int path_size = static_cast<int>(path.size());
    const int wide_size =
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), path_size, nullptr, 0);
    if (wide_size <= 0) {
        return;
    }
    const auto size = static_cast<std::size_t>(wide_size);
    name_ = static_cast<wchar_t*>(std::malloc((size + 1) * sizeof(wchar_t)));
    if (name_ == nullptr) {
        error_ = FileError::out_of_memory;
        return;
    }
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), path_size, name_, wide_size);
    name_[size] = L'\0';
#else
    name_ = static_cast<char*>(std::malloc(path.size() + 1));
    if (name_ == nullptr) {
        error_ = FileError::out_of_memory;
        return;
    }
    std::memcpy(name_, path.data(), path.size());
    name_[path.size()] = '\0';
#endif
}

NativePath::~NativePath() {
    std::free(name_);
}

namespace {

#ifdef _WIN32
std::FILE* open_file(const NativePath& name, const wchar_t* mode) noexcept {
    if (name.get() == nullptr) {
        return nullptr;
    }
    std::FILE* file = nullptr;
    if (_wfopen_s(&file, name.get(), mode) != 0) {
        file = nullptr;
    }
    return file;
}
#else
std::FILE* open_file(const NativePath& name, const char* mode) noexcept {
    if (name.get() == nullptr) {
        return nullptr;
    }
    return std::fopen(name.get(), mode);
}
#endif

} // namespace

std::FILE* open_for_read(const NativePath& name) noexcept {
#ifdef _WIN32
    return open_file(name, L"rb");
#else
    return open_file(name, "rb");
#endif
}

std::FILE* open_for_write(const NativePath& name) noexcept {
#ifdef _WIN32
    return open_file(name, L"wb");
#else
    return open_file(name, "wb");
#endif
}

} // namespace RAKIT_DESKTOP_NAMESPACE
