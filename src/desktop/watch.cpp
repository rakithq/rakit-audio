#include "desktop/file_system.hpp"
#include "rakit_audio.h"
#include "rakit_audio_desktop.h"

#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <string_view>

using rakit::audio::desktop::FileStamp;
using rakit::audio::desktop::stamp_file;

namespace {

// A file changed when its stamp is new and then stays the same for this time:
// an editor can write a file in more than one step.
constexpr std::chrono::milliseconds settle_time{100};

// A file that the file interface of a watch read, or tried to read.
struct WatchedFile {
    // The path as the load got it, from malloc, with no terminating zero.
    char* path = nullptr;
    std::size_t path_size = 0;
    // The state of the file at its first read or its last reported change.
    FileStamp base;
    // A new state that must stay the same for settle_time.
    FileStamp pending;
    bool has_pending = false;
    std::chrono::steady_clock::time_point pending_since;

    [[nodiscard]] std::string_view name() const noexcept { return {path, path_size}; }
};

} // namespace

struct rkau_desktop_watch {
    const rkau_desktop_files* files = nullptr;
    rkau_file_interface reader{};
    WatchedFile* watched = nullptr;
    std::size_t count = 0;
    std::size_t capacity = 0;
    // The next file that a poll looks at.
    std::size_t next = 0;
};

namespace {

// Records the state of the file at `path` before its first read. Gives false
// when there is no memory for a new record.
bool record(rkau_desktop_watch& watch, std::string_view path) noexcept {
    for (std::size_t index = 0; index < watch.count; ++index) {
        if (watch.watched[index].name() == path) {
            // A change since the state of the record still gets its report:
            // the load can be for a part of the context only, such as one of
            // two events that use the file.
            return true;
        }
    }
    if (watch.count == watch.capacity) {
        constexpr std::size_t first_capacity = 8;
        const std::size_t capacity = watch.capacity == 0 ? first_capacity : watch.capacity * 2;
        void* larger = std::realloc(watch.watched, capacity * sizeof(WatchedFile));
        if (larger == nullptr) {
            return false;
        }
        watch.watched = static_cast<WatchedFile*>(larger);
        watch.capacity = capacity;
    }
    auto* name = static_cast<char*>(std::malloc(path.empty() ? 1 : path.size()));
    if (name == nullptr) {
        return false;
    }
    std::memcpy(name, path.data(), path.size());
    WatchedFile& file = watch.watched[watch.count];
    file = WatchedFile();
    file.path = name;
    file.path_size = path.size();
    file.base = stamp_file(watch.files, path);
    ++watch.count;
    return true;
}

// Looks at `file` now. Gives true once for each change that settled.
bool take_change(const rkau_desktop_files* files, WatchedFile& file) noexcept {
    const FileStamp stamp = stamp_file(files, file.name());
    if (stamp == file.base) {
        file.has_pending = false;
        return false;
    }
    const auto now = std::chrono::steady_clock::now();
    if (!file.has_pending || stamp != file.pending) {
        file.pending = stamp;
        file.has_pending = true;
        file.pending_since = now;
        return false;
    }
    if (now - file.pending_since < settle_time) {
        return false;
    }
    file.base = stamp;
    file.has_pending = false;
    return true;
}

// NOLINTNEXTLINE(misc-const-correctness): the type must be the type of rkau_file_interface.load.
rkau_result load(void* user_data, const char* path, std::size_t path_length, const void** out_data,
                 std::size_t* out_size) noexcept {
    auto& watch = *static_cast<rkau_desktop_watch*>(user_data);
    if (out_data == nullptr || out_size == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_data = nullptr;
    *out_size = 0;
    if (path == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    // The state comes before the read: a change during the read gives one
    // more report, never a lost one.
    if (!record(watch, std::string_view(path, path_length))) {
        return RKAU_ERROR_OUT_OF_MEMORY;
    }
    return watch.reader.load(watch.reader.user_data, path, path_length, out_data, out_size);
}

// NOLINTNEXTLINE(misc-const-correctness): the type must be the type of rkau_file_interface.release.
void release(void* user_data, const void* data, std::size_t size) noexcept {
    const auto& watch = *static_cast<const rkau_desktop_watch*>(user_data);
    watch.reader.release(watch.reader.user_data, data, size);
}

} // namespace

extern "C" rkau_result rkau_desktop_watch_create(rkau_desktop_files* files,
                                                 rkau_desktop_watch** out_watch) {
    if (out_watch == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_watch = nullptr;
    rkau_file_interface reader;
    if (rkau_desktop_files_get_interface(files, &reader) != RKAU_OK) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    auto* watch = static_cast<rkau_desktop_watch*>(std::malloc(sizeof(rkau_desktop_watch)));
    if (watch == nullptr) {
        return RKAU_ERROR_OUT_OF_MEMORY;
    }
    *watch = rkau_desktop_watch{};
    watch->files = files;
    watch->reader = reader;
    *out_watch = watch;
    return RKAU_OK;
}

extern "C" rkau_result rkau_desktop_watch_destroy(rkau_desktop_watch* watch) {
    if (watch == nullptr) {
        return RKAU_OK;
    }
    for (std::size_t index = 0; index < watch->count; ++index) {
        std::free(watch->watched[index].path);
    }
    std::free(watch->watched);
    std::free(watch);
    return RKAU_OK;
}

// NOLINTNEXTLINE(misc-const-correctness): the file interface changes the watch.
extern "C" rkau_result rkau_desktop_watch_get_interface(rkau_desktop_watch* watch,
                                                        rkau_file_interface* out_interface) {
    if (out_interface == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_interface = rkau_file_interface{};
    if (watch == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_interface = rkau_file_interface{.user_data = watch, .load = &load, .release = &release};
    return RKAU_OK;
}

extern "C" rkau_result rkau_desktop_watch_poll(rkau_desktop_watch* watch, const char** out_path,
                                               std::size_t* out_path_length) {
    if (out_path != nullptr) {
        *out_path = nullptr;
    }
    if (out_path_length != nullptr) {
        *out_path_length = 0;
    }
    if (watch == nullptr || out_path == nullptr || out_path_length == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    while (watch->next < watch->count) {
        WatchedFile& file = watch->watched[watch->next];
        ++watch->next;
        if (take_change(watch->files, file)) {
            *out_path = file.path;
            *out_path_length = file.path_size;
            return RKAU_OK;
        }
    }
    watch->next = 0;
    return RKAU_OK;
}
