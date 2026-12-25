// Makes the file sizes and offsets 64-bit on a 32-bit Linux too. It must come
// before the first system header.
#if !defined(_WIN32) && !defined(_FILE_OFFSET_BITS)
// NOLINTBEGIN(bugprone-reserved-identifier,readability-identifier-naming): a name of the C library.
// NOLINTNEXTLINE(cppcoreguidelines-macro-usage): the C library reads it as a macro.
#define _FILE_OFFSET_BITS 64
// NOLINTEND(bugprone-reserved-identifier,readability-identifier-naming)
#endif

#include "desktop/stream_file.hpp"

#include "desktop/native_path.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <new>
#include <string_view>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace rakit::audio::desktop {

namespace {

// The most bytes of one call: the calls of the operating systems do not take
// all sizes of size_t.
constexpr std::size_t max_call_size = std::size_t{1} << 30U;

#ifdef _WIN32

void* open_handle(const NativePath& name) noexcept {
    // All kinds of sharing, so that an editor can save the file while it
    // plays. A folder does not open without FILE_FLAG_BACKUP_SEMANTICS.
    return CreateFileW(name.get(), GENERIC_READ,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
}

bool is_open(const void* handle) noexcept {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-cstyle-cast,performance-no-int-to-ptr): a macro of
    // Windows.
    return handle != INVALID_HANDLE_VALUE;
}

// Reads up to `size` bytes, at most max_call_size. Gives 0 at the end of the
// file and on a failure.
std::size_t read_some(void* handle, std::uint64_t offset, void* buffer, std::size_t size) noexcept {
    constexpr unsigned high_shift = 32;
    OVERLAPPED place{};
    place.Offset = static_cast<DWORD>(offset);
    place.OffsetHigh = static_cast<DWORD>(offset >> high_shift);
    DWORD done = 0;
    if (ReadFile(handle, buffer, static_cast<DWORD>(size), &done, &place) == 0) {
        return 0;
    }
    return done;
}

#else

int open_handle(const NativePath& name) noexcept {
    // With O_NONBLOCK, the open of a pipe does not wait for a writer. It
    // changes nothing for a regular file.
    while (true) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): the function of the operating system.
        const int handle = ::open(name.get(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
        if (handle >= 0 || errno != EINTR) {
            return handle;
        }
    }
}

bool is_open(int handle) noexcept {
    return handle >= 0;
}

std::size_t read_some(int handle, std::uint64_t offset, void* buffer, std::size_t size) noexcept {
    while (true) {
        // NOLINTNEXTLINE(misc-include-cleaner): unistd.h gives off_t, but from a private header.
        const auto done = ::pread(handle, buffer, size, static_cast<off_t>(offset));
        if (done >= 0) {
            return static_cast<std::size_t>(done);
        }
        if (errno != EINTR) {
            return 0;
        }
    }
}

#endif

} // namespace

std::expected<StreamFile*, FileError> StreamFile::open(std::string_view path) noexcept {
    const NativePath name(path);
    if (name.get() == nullptr) {
        return std::unexpected(name.error());
    }
    // NOLINTNEXTLINE(misc-misplaced-const): the handle is a pointer on Windows only.
    const Handle handle = open_handle(name);
    if (!is_open(handle)) {
        return std::unexpected(FileError::read_failed);
    }
    auto* file = new (std::nothrow) StreamFile(handle);
    if (file == nullptr) {
        // An object on the stack closes the handle.
        const StreamFile closer(handle);
        return std::unexpected(FileError::out_of_memory);
    }
    if (!file->find_size()) {
        delete file;
        return std::unexpected(FileError::read_failed);
    }
    return file;
}

StreamFile::~StreamFile() {
#ifdef _WIN32
    CloseHandle(handle_);
#else
    ::close(handle_);
#endif
}

bool StreamFile::find_size() noexcept {
#ifdef _WIN32
    LARGE_INTEGER size{};
    if (GetFileType(handle_) != FILE_TYPE_DISK || GetFileSizeEx(handle_, &size) == 0) {
        return false;
    }
    size_ = static_cast<std::uint64_t>(size.QuadPart);
#else
    struct stat status{};
    if (::fstat(handle_, &status) != 0 || !S_ISREG(status.st_mode)) {
        return false;
    }
    size_ = static_cast<std::uint64_t>(status.st_size);
#endif
    return true;
}

std::size_t StreamFile::read(std::uint64_t offset, void* buffer, std::size_t size) const noexcept {
    // The operating system can give fewer bytes than asked before the end of
    // the file, so ask for the rest.
    std::size_t done = 0;
    while (done < size) {
        const std::size_t got =
            read_some(handle_, offset + done, static_cast<std::byte*>(buffer) + done,
                      std::min(size - done, max_call_size));
        if (got == 0) {
            break;
        }
        done += got;
    }
    return done;
}

} // namespace rakit::audio::desktop
