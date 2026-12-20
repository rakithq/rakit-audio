// A family file (the desktop helpers ADR in docs/adr): no library name and
// no library type in it.
#include "desktop/watch_list.hpp"

#include "desktop/file_system.hpp"
#include "desktop/namespace.hpp"
#include "desktop/native_path.hpp"

#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <expected>
#include <string_view>

namespace RAKIT_DESKTOP_NAMESPACE {

struct WatchList::WatchedFile {
    // The path as the record got it, from the C heap, with no terminating
    // zero.
    char* path = nullptr;
    std::size_t path_size = 0;
    // The state of the file at its record or its last reported change.
    FileStamp base;
    // A new state that must stay the same for settle_time.
    FileStamp pending;
    bool has_pending = false;
    // A record after `base` got another state: a user of the file has data
    // that is not the data of `base`, so a return to `base` is a change too.
    bool read_other_state = false;
    std::chrono::steady_clock::time_point pending_since;

    [[nodiscard]] std::string_view name() const noexcept { return {path, path_size}; }
};

WatchList::WatchList(StampFunction stamp, void* stamp_user_data) noexcept
    : stamp_(stamp), stamp_user_data_(stamp_user_data) {}

WatchList::~WatchList() {
    for (std::size_t index = 0; index < count_; ++index) {
        std::free(files_[index].path);
    }
    std::free(files_);
}

FileStamp WatchList::stamp_of(std::string_view path) const noexcept {
    if (stamp_ == nullptr) {
        return stamp_file(path);
    }
    return stamp_(stamp_user_data_, path);
}

std::expected<void, FileError> WatchList::record(std::string_view path) noexcept {
    for (std::size_t index = 0; index < count_; ++index) {
        WatchedFile& file = files_[index];
        if (file.name() == path) {
            if (stamp_of(path) != file.base) {
                file.read_other_state = true;
            }
            return {};
        }
    }
    if (count_ == capacity_) {
        constexpr std::size_t first_capacity = 8;
        const std::size_t capacity = capacity_ == 0 ? first_capacity : capacity_ * 2;
        void* larger = std::realloc(files_, capacity * sizeof(WatchedFile));
        if (larger == nullptr) {
            return std::unexpected(FileError::out_of_memory);
        }
        files_ = static_cast<WatchedFile*>(larger);
        capacity_ = capacity;
    }
    // malloc(0) can give null, so an empty path gets one byte.
    auto* name = static_cast<char*>(std::malloc(path.empty() ? 1 : path.size()));
    if (name == nullptr) {
        return std::unexpected(FileError::out_of_memory);
    }
    if (!path.empty()) {
        std::memcpy(name, path.data(), path.size());
    }
    WatchedFile& file = files_[count_];
    file = WatchedFile();
    file.path = name;
    file.path_size = path.size();
    file.base = stamp_of(path);
    ++count_;
    return {};
}

bool WatchList::take_change(WatchedFile& file,
                            std::chrono::steady_clock::time_point now) const noexcept {
    const FileStamp now_stamp = stamp_of(file.name());
    if (now_stamp == file.base && !file.read_other_state) {
        // The file went back to its old state: no change to report.
        file.has_pending = false;
        return false;
    }
    if (!file.has_pending || now_stamp != file.pending) {
        file.pending = now_stamp;
        file.has_pending = true;
        file.pending_since = now;
        return false;
    }
    if (now - file.pending_since < settle_time) {
        return false;
    }
    file.base = now_stamp;
    file.has_pending = false;
    file.read_other_state = false;
    return true;
}

void WatchList::poll(std::chrono::steady_clock::time_point now, ChangedFunction changed,
                     void* changed_user_data) noexcept {
    // `changed` can record paths, which can move the array: use indices.
    for (std::size_t index = next_; index < count_; ++index) {
        if (!take_change(files_[index], now)) {
            continue;
        }
        if (!changed(changed_user_data, files_[index].name())) {
            next_ = index + 1;
            return;
        }
    }
    next_ = 0;
}

} // namespace RAKIT_DESKTOP_NAMESPACE
