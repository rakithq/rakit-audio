#include "desktop/file_system.hpp"
#include "desktop/files.hpp"
#include "desktop/watch_list.hpp"
#include "rakit_audio.h"
#include "rakit_audio_desktop.h"

#include <chrono>
#include <cstddef>
#include <new>
#include <string_view>

using rakit::audio::desktop::FileStamp;
using rakit::audio::desktop::ReadAgain;
using rakit::audio::desktop::WatchList;

namespace {

// The state of a file through the root folder of the desktop file interface.
// NOLINTNEXTLINE(misc-const-correctness): the type must be the type of StampFunction.
FileStamp stamp(void* user_data, std::string_view path) noexcept {
    return rakit::audio::desktop::stamp_desktop_file(
        static_cast<const rkau_desktop_files*>(user_data), path);
}

} // namespace

struct rkau_desktop_watch {
    rkau_desktop_watch(rkau_desktop_files* files, const rkau_file_interface& file_reader) noexcept
        : reader(file_reader), list(ReadAgain::keep_state, &stamp, files) {}

    rkau_file_interface reader;
    // A second read of a file keeps the state of the first read: the load
    // can be for a part of the context only, such as one of two events that
    // use the file, so a change since the first read must still be reported.
    WatchList list;
};

namespace {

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
    if (!watch.list.record(std::string_view(path, path_length))) {
        return RKAU_ERROR_OUT_OF_MEMORY;
    }
    return watch.reader.load(watch.reader.user_data, path, path_length, out_data, out_size);
}

// NOLINTNEXTLINE(misc-const-correctness): the type must be the type of rkau_file_interface.release.
void release(void* user_data, const void* data, std::size_t size) noexcept {
    const auto& watch = *static_cast<const rkau_desktop_watch*>(user_data);
    watch.reader.release(watch.reader.user_data, data, size);
}

// The first changed path of a poll.
struct FirstChange {
    std::string_view path;
    bool found = false;

    // Keeps the path and stops the poll, so that one call of
    // rkau_desktop_watch_poll gives one path.
    static bool take(void* user_data, std::string_view path) noexcept {
        auto& change = *static_cast<FirstChange*>(user_data);
        change.path = path;
        change.found = true;
        return false;
    }
};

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
    auto* watch = new (std::nothrow) rkau_desktop_watch(files, reader);
    if (watch == nullptr) {
        return RKAU_ERROR_OUT_OF_MEMORY;
    }
    *out_watch = watch;
    return RKAU_OK;
}

// NOLINTNEXTLINE(misc-const-correctness): the public header gives the type of the handle.
extern "C" rkau_result rkau_desktop_watch_destroy(rkau_desktop_watch* watch) {
    delete watch;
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
    // One path for each call: the poll stops at the first change, and the
    // next call goes on at the next file. A call with no change ends the pass.
    FirstChange change;
    watch->list.poll(std::chrono::steady_clock::now(), &FirstChange::take, &change);
    if (change.found) {
        *out_path = change.path.data();
        *out_path_length = change.path.size();
    }
    return RKAU_OK;
}
