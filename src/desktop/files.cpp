#include "desktop/files.hpp"

#include "desktop/file_system.hpp"
#include "desktop/native_path.hpp"
#include "desktop/stream_file.hpp"
#include "rakit_audio.h"
#include "rakit_audio_desktop.h"

#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <expected>
#include <new>
#include <string_view>

namespace {

using rakit::audio::desktop::FileData;
using rakit::audio::desktop::FileError;
using rakit::audio::desktop::FileStamp;
using rakit::audio::desktop::StreamFile;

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
        return rakit::audio::desktop::stamp_file(full);
    }

    [[nodiscard]] std::expected<StreamFile*, FileError> open(std::string_view path) const noexcept {
        HeapBlock memory;
        std::string_view full = path;
        // An empty path names no file, not the root folder.
        if (path.empty()) {
            return std::unexpected(FileError::invalid_path);
        }
        if (!add_root(full, memory)) {
            return std::unexpected(FileError::out_of_memory);
        }
        return StreamFile::open(full);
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
        const std::expected<FileData, FileError> file = rakit::audio::desktop::read_file(path);
        if (!file) {
            return rakit::audio::desktop::to_result(file.error());
        }
        *out_data = file->data;
        *out_size = file->size;
        return RKAU_OK;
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
    rakit::audio::desktop::free_file(data);
}

} // namespace

namespace rakit::audio::desktop {

FileStamp stamp_desktop_file(const rkau_desktop_files* files, std::string_view path) noexcept {
    return from_handle(files)->stamp(path);
}

rkau_result to_result(FileError error) noexcept {
    switch (error) {
    case FileError::out_of_memory:
        return RKAU_ERROR_OUT_OF_MEMORY;
    case FileError::invalid_path:
    case FileError::read_failed:
        return RKAU_ERROR_FILE_READ;
    }
    return RKAU_ERROR_FILE_READ;
}

std::expected<StreamFile*, FileError> open_desktop_file(const rkau_desktop_files* files,
                                                        std::string_view path) noexcept {
    return from_handle(files)->open(path);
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
