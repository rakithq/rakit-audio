// A family file (the desktop helpers ADR in docs/adr): no library name and
// no library type in it.
#pragma once

#include "desktop/file_system.hpp"
#include "desktop/namespace.hpp"
#include "desktop/native_path.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>

// NOLINTNEXTLINE(modernize-concat-nested-namespaces): the name from the macro is already one name.
namespace RAKIT_DESKTOP_NAMESPACE {

// What a record of a path that the list already has does.
enum class ReadAgain : std::uint8_t {
    // The record takes the state of the file now: the new read has the
    // changes, so there is nothing to report.
    take_new_state,
    // The record keeps its state: a change since that state is still
    // reported, because the new read can be for a part of the data only.
    keep_state,
};

// Gives the state of the file at `path`, for a list whose paths need more
// than stamp_file(), for example a root folder in front of them.
using StampFunction = FileStamp (*)(void* user_data, std::string_view path) noexcept;

// Gets the path of a file that changed. Gives false to stop the poll: the
// next poll then starts at the next file.
using ChangedFunction = bool (*)(void* user_data, std::string_view path) noexcept;

// The files to watch for changes, with the state of each file at its read.
// A poll finds a change by the time of the last change and the size, with
// no notices from the operating system.
class WatchList {
  public:
    // A change must stay the same for this time before a poll reports it,
    // because an editor can write a file in more than one step.
    static constexpr std::chrono::milliseconds settle_time{100};

    // With no `stamp`, the list uses stamp_file().
    explicit WatchList(ReadAgain read_again, StampFunction stamp = nullptr,
                       void* stamp_user_data = nullptr) noexcept;
    ~WatchList();
    WatchList(const WatchList&) = delete;
    WatchList& operator=(const WatchList&) = delete;
    WatchList(WatchList&&) = delete;
    WatchList& operator=(WatchList&&) = delete;

    // Records the state of the file at `path` now. Call it before each read
    // of the file: a change during the read then gives one more report,
    // never a lost one. Fails with FileError::out_of_memory.
    [[nodiscard]] std::expected<void, FileError> record(std::string_view path) noexcept;

    // Gives `changed` the path of each recorded file whose new state stayed
    // the same for settle_time at `now`, once for each change. The path is
    // the path of the record. `changed` can record more paths.
    void poll(std::chrono::steady_clock::time_point now, ChangedFunction changed,
              void* changed_user_data) noexcept;

    // The number of recorded paths.
    [[nodiscard]] std::size_t size() const noexcept { return count_; }

  private:
    struct WatchedFile;

    [[nodiscard]] FileStamp stamp_of(std::string_view path) const noexcept;
    [[nodiscard]] bool take_change(WatchedFile& file,
                                   std::chrono::steady_clock::time_point now) const noexcept;

    ReadAgain read_again_;
    StampFunction stamp_;
    void* stamp_user_data_;
    WatchedFile* files_ = nullptr;
    std::size_t count_ = 0;
    std::size_t capacity_ = 0;
    // The file where the next poll starts.
    std::size_t next_ = 0;
};

} // namespace RAKIT_DESKTOP_NAMESPACE
