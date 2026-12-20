#include "desktop/file_system.hpp"
#include "desktop/native_path.hpp"
#include "rakit_audio.h"
#include "rakit_audio_desktop.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <new>
#include <string_view>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <sys/stat.h>
#endif

namespace {

using rakit::audio::desktop::FileStamp;
using rakit::audio::desktop::NativePath;
using rakit::audio::desktop::open_for_read;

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

// Memory from the C heap that is freed at the end of a scope, unless the
// owner takes it.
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

// Reads all bytes of an open file into memory from the C heap.
rkau_result read_all(std::FILE* file, const void** out_data, std::size_t* out_size) noexcept {
    // Read in blocks that double in size, so that the size of the file is
    // not needed first: not all files can tell their size.
    constexpr std::size_t first_capacity = 4096;
    std::size_t capacity = first_capacity;
    std::size_t size = 0;
    HeapBlock bytes;
    if (!bytes.resize(capacity)) {
        return RKAU_ERROR_OUT_OF_MEMORY;
    }
    while (true) {
        size += std::fread(bytes.get() + size, 1, capacity - size, file);
        if (size < capacity) {
            break;
        }
        if (!bytes.resize(capacity * 2)) {
            return RKAU_ERROR_OUT_OF_MEMORY;
        }
        capacity *= 2;
    }
    // A folder opens on some systems, but its read fails.
    if (std::ferror(file) != 0) {
        return RKAU_ERROR_FILE_READ;
    }
    *out_data = bytes.take();
    *out_size = size;
    return RKAU_OK;
}

// A backslash separates folders only on Windows: elsewhere, it is a part of
// a name.
bool is_separator(char character) noexcept {
#ifdef _WIN32
    return character == '/' || character == '\\';
#else
    return character == '/';
#endif
}

// True for a path that does not start at the working directory or a root
// folder.
bool is_absolute(std::string_view path) noexcept {
    const bool from_root = !path.empty() && is_separator(path.front());
#ifdef _WIN32
    // A drive letter: "C:".
    const auto is_letter = [](char character) noexcept {
        return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z');
    };
    return from_root || (path.size() >= 2 && is_letter(path[0]) && path[1] == ':');
#else
    return from_root;
#endif
}

// The state of the file `name` now.
FileStamp stamp_of(const NativePath& name) noexcept {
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
    constexpr std::int64_t nanoseconds_per_second = 1000000000;
#ifdef __APPLE__
    const timespec& changed = status.st_mtimespec;
#else
    const timespec& changed = status.st_mtim;
#endif
    return FileStamp{
        .exists = true,
        .time = (static_cast<std::int64_t>(changed.tv_sec) * nanoseconds_per_second) +
                static_cast<std::int64_t>(changed.tv_nsec),
        .size = static_cast<std::uint64_t>(status.st_size),
    };
#endif
}

// The desktop file interface: the root folder, with a separator at its end,
// or empty.
class DesktopFiles {
  public:
    DesktopFiles(char* root, std::size_t root_size) noexcept : root_(root), root_size_(root_size) {}
    ~DesktopFiles() { std::free(root_); }
    DesktopFiles(const DesktopFiles&) = delete;
    DesktopFiles& operator=(const DesktopFiles&) = delete;
    DesktopFiles(DesktopFiles&&) = delete;
    DesktopFiles& operator=(DesktopFiles&&) = delete;

    [[nodiscard]] rkau_result load(std::string_view path, const void** out_data,
                                   std::size_t* out_size) const noexcept {
        HeapBlock memory;
        std::string_view full = path;
        if (!add_root(full, memory)) {
            return RKAU_ERROR_OUT_OF_MEMORY;
        }
        return read_file(full, out_data, out_size);
    }

    [[nodiscard]] FileStamp stamp(std::string_view path) const noexcept {
        HeapBlock memory;
        std::string_view full = path;
        if (!add_root(full, memory)) {
            return {};
        }
        return stamp_of(NativePath(full));
    }

  private:
    // Puts the root folder in front of a relative `path`, in `memory`. Gives
    // false when the C heap has no memory.
    [[nodiscard]] bool add_root(std::string_view& path, HeapBlock& memory) const noexcept {
        if (root_size_ == 0 || is_absolute(path)) {
            return true;
        }
        const std::size_t size = root_size_ + path.size();
        if (!memory.resize(size)) {
            return false;
        }
        std::memcpy(memory.get(), root_, root_size_);
        std::memcpy(memory.get() + root_size_, path.data(), path.size());
        path = std::string_view(reinterpret_cast<const char*>(memory.get()), size);
        return true;
    }

    static rkau_result read_file(std::string_view path, const void** out_data,
                                 std::size_t* out_size) noexcept {
        const NativePath name(path);
        if (name.result() == RKAU_ERROR_OUT_OF_MEMORY) {
            return RKAU_ERROR_OUT_OF_MEMORY;
        }
        std::FILE* file = open_for_read(name);
        if (file == nullptr) {
            return RKAU_ERROR_FILE_READ;
        }
        const FileCloser closer(file);
        return read_all(file, out_data, out_size);
    }

    char* root_;
    std::size_t root_size_;
};

rkau_desktop_files* to_handle(DesktopFiles* files) noexcept {
    return reinterpret_cast<rkau_desktop_files*>(files);
}

DesktopFiles* from_handle(rkau_desktop_files* files) noexcept {
    return reinterpret_cast<DesktopFiles*>(files);
}

const DesktopFiles* from_handle(const rkau_desktop_files* files) noexcept {
    return reinterpret_cast<const DesktopFiles*>(files);
}

// NOLINTNEXTLINE(misc-const-correctness): the type must be the type of rkau_file_interface.load.
rkau_result load(void* user_data, const char* path, std::size_t path_length, const void** out_data,
                 std::size_t* out_size) noexcept {
    if (out_data == nullptr || out_size == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_data = nullptr;
    *out_size = 0;
    if (path == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    return static_cast<const DesktopFiles*>(user_data)->load(std::string_view(path, path_length),
                                                             out_data, out_size);
}

void release(void* /*user_data*/, const void* data, std::size_t /*size*/) noexcept {
    // The memory came from the C heap in read_all(): it is not const.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): the interface gives the data as const.
    std::free(const_cast<void*>(data));
}

} // namespace

namespace rakit::audio::desktop {

FileStamp stamp_file(const rkau_desktop_files* files, std::string_view path) noexcept {
    return from_handle(files)->stamp(path);
}

} // namespace rakit::audio::desktop

extern "C" rkau_result rkau_desktop_files_create(const char* root, std::size_t root_length,
                                                 rkau_desktop_files** out_files) {
    if (out_files == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_files = nullptr;
    if (root == nullptr && root_length > 0) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::string_view root_text =
        root_length == 0 ? std::string_view() : std::string_view(root, root_length);
    if (root_text.contains('\0')) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    // The root keeps a separator at its end, so that a load only appends the
    // path.
    const bool add_separator = !root_text.empty() && !is_separator(root_text.back());
    const std::size_t root_size = root_text.size() + (add_separator ? 1 : 0);
    char* root_copy = nullptr;
    if (root_size > 0) {
        root_copy = static_cast<char*>(std::malloc(root_size));
        if (root_copy == nullptr) {
            return RKAU_ERROR_OUT_OF_MEMORY;
        }
        std::memcpy(root_copy, root_text.data(), root_text.size());
        if (add_separator) {
            root_copy[root_text.size()] = '/';
        }
    }
    auto* files = new (std::nothrow) DesktopFiles(root_copy, root_size);
    if (files == nullptr) {
        std::free(root_copy);
        return RKAU_ERROR_OUT_OF_MEMORY;
    }
    *out_files = to_handle(files);
    return RKAU_OK;
}

extern "C" rkau_result rkau_desktop_files_destroy(rkau_desktop_files* files) {
    delete from_handle(files);
    return RKAU_OK;
}

extern "C" rkau_result rkau_desktop_files_get_interface(rkau_desktop_files* files,
                                                        rkau_file_interface* out_interface) {
    if (out_interface == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_interface = rkau_file_interface{};
    if (files == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_interface =
        rkau_file_interface{.user_data = from_handle(files), .load = &load, .release = &release};
    return RKAU_OK;
}
