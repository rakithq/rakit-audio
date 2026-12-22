// A family file (the desktop helpers ADR in docs/adr): no library name and
// no library type in it.
#include "desktop/file_system.hpp"

#include "desktop/namespace.hpp"
#include "desktop/native_path.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <expected>
#include <string_view>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <sys/stat.h>
#endif

namespace RAKIT_DESKTOP_NAMESPACE {

namespace {

// Closes a file at the end of a scope.
class FileCloser {
  public:
    explicit FileCloser(std::FILE* file) noexcept : file_(file) {}
    ~FileCloser() {
        if (file_ != nullptr) {
            std::fclose(file_);
        }
    }
    FileCloser(const FileCloser&) = delete;
    FileCloser& operator=(const FileCloser&) = delete;
    FileCloser(FileCloser&&) = delete;
    FileCloser& operator=(FileCloser&&) = delete;

  private:
    std::FILE* file_;
};

// Memory from the C heap. The block frees the memory at the end of a scope,
// unless the owner takes it.
class HeapBlock {
  public:
    HeapBlock() noexcept = default;
    ~HeapBlock() { std::free(bytes_); }
    HeapBlock(const HeapBlock&) = delete;
    HeapBlock& operator=(const HeapBlock&) = delete;
    HeapBlock(HeapBlock&&) = delete;
    HeapBlock& operator=(HeapBlock&&) = delete;

    // Changes the size of the block. Gives false, and keeps the old block,
    // when the C heap has no memory.
    [[nodiscard]] bool resize(std::size_t size) noexcept {
        void* larger = std::realloc(bytes_, size);
        if (larger == nullptr) {
            return false;
        }
        bytes_ = static_cast<unsigned char*>(larger);
        return true;
    }
    [[nodiscard]] unsigned char* get() const noexcept { return bytes_; }
    // Gives the block to the caller, who must free it.
    [[nodiscard]] unsigned char* take() noexcept {
        unsigned char* bytes = bytes_;
        bytes_ = nullptr;
        return bytes;
    }

  private:
    unsigned char* bytes_ = nullptr;
};

// Reads all bytes of an open file.
std::expected<FileData, FileError> read_all(std::FILE* file) noexcept {
    // Read in blocks that double in size, so that the size of the file is
    // not needed first: not all files can tell their size.
    constexpr std::size_t first_capacity = 4096;
    std::size_t capacity = first_capacity;
    std::size_t size = 0;
    HeapBlock bytes;
    if (!bytes.resize(capacity)) {
        return std::unexpected(FileError::out_of_memory);
    }
    while (true) {
        size += std::fread(bytes.get() + size, 1, capacity - size, file);
        if (size < capacity) {
            break;
        }
        if (!bytes.resize(capacity * 2)) {
            return std::unexpected(FileError::out_of_memory);
        }
        capacity *= 2;
    }
    // A folder opens on some systems, but its read fails.
    if (std::ferror(file) != 0) {
        return std::unexpected(FileError::read_failed);
    }
    return FileData{.data = bytes.take(), .size = size};
}

} // namespace

std::expected<FileData, FileError> read_file(std::string_view path) noexcept {
    const NativePath name(path);
    if (name.get() == nullptr) {
        return std::unexpected(name.error());
    }
    std::FILE* file = open_for_read(name);
    if (file == nullptr) {
        return std::unexpected(FileError::read_failed);
    }
    const FileCloser closer(file);
    return read_all(file);
}

void free_file(const void* data) noexcept {
    // The memory came from the C heap in read_all(): it is not const.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): the interface gives the data as const.
    std::free(const_cast<void*>(data));
}

FileStamp stamp_file(std::string_view path) noexcept {
    const NativePath name(path);
    if (name.get() == nullptr) {
        return {};
    }
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (GetFileAttributesExW(name.get(), GetFileExInfoStandard, &data) == 0) {
        return {};
    }
    const std::uint64_t time = (std::uint64_t{data.ftLastWriteTime.dwHighDateTime} << 32U) |
                               data.ftLastWriteTime.dwLowDateTime;
    return FileStamp{
        .exists = true,
        .time = static_cast<std::int64_t>(time),
        .size = (std::uint64_t{data.nFileSizeHigh} << 32U) | data.nFileSizeLow,
    };
#else
    struct stat status{};
    if (stat(name.get(), &status) != 0) {
        return {};
    }
    constexpr std::uint64_t nanoseconds_per_second = 1000000000;
#ifdef __APPLE__
    const timespec& changed = status.st_mtimespec;
#else
    const timespec& changed = status.st_mtim;
#endif
    // The time in nanoseconds. After the year 2262 it has more nanoseconds
    // than a signed 64-bit number holds, so the sum uses unsigned numbers,
    // which wrap around. Two different times then still give two different
    // stamps, and a stamp is only compared for equality.
    const std::uint64_t nanoseconds =
        (static_cast<std::uint64_t>(changed.tv_sec) * nanoseconds_per_second) +
        static_cast<std::uint64_t>(changed.tv_nsec);
    return FileStamp{
        .exists = true,
        .time = static_cast<std::int64_t>(nanoseconds),
        .size = static_cast<std::uint64_t>(status.st_size),
    };
#endif
}

} // namespace RAKIT_DESKTOP_NAMESPACE
