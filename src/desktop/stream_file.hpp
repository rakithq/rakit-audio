// One open file of the desktop streams.
#pragma once

#include "desktop/native_path.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>

namespace rakit::audio::desktop {

class StreamFile {
  public:
    // Opens the regular file at `path` (UTF-8, absolute or relative to the
    // working directory) for reads. The object comes from the C heap: delete
    // it to close the file. Fails with FileError::read_failed for a folder, a
    // pipe or a device, and does not wait for one.
    //
    // Other programs can write, replace and delete the file while it is open.
    // After a replace or a delete, the reads go on in the old file. On Windows,
    // only a move of another file over the open one fails (MoveFileEx).
    [[nodiscard]] static std::expected<StreamFile*, FileError> open(std::string_view path) noexcept;

    ~StreamFile();
    StreamFile(const StreamFile&) = delete;
    StreamFile& operator=(const StreamFile&) = delete;
    StreamFile(StreamFile&&) = delete;
    StreamFile& operator=(StreamFile&&) = delete;

    // The size in bytes at the open.
    [[nodiscard]] std::uint64_t size() const noexcept { return size_; }

    // Reads `size` bytes at `offset` into `buffer`, and gives the bytes that
    // it read: fewer when the file ends before that, or when a read fails.
    [[nodiscard]] std::size_t read(std::uint64_t offset, void* buffer,
                                   std::size_t size) const noexcept;

  private:
#ifdef _WIN32
    // A HANDLE of Windows.
    using Handle = void*;
#else
    // A file descriptor.
    using Handle = int;
#endif
    explicit StreamFile(Handle handle) noexcept : handle_(handle) {}

    // Sets size_. Gives false for a file that is not a regular file.
    [[nodiscard]] bool find_size() noexcept;

    Handle handle_;
    std::uint64_t size_ = 0;
};

} // namespace rakit::audio::desktop
