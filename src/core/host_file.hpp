// The bytes of a file from the host file interface.
#pragma once

#include "core/error.hpp"
#include "rakit_audio.h"

#include <cstddef>
#include <expected>
#include <string_view>

namespace rakit::audio {

// The bytes of a file from the host file interface, released at the end of
// the scope.
class HostFile {
  public:
    explicit HostFile(const rkau_file_interface& files) noexcept : files_(&files) {}
    ~HostFile() {
        // A successful load can give null data for an empty file, and it
        // still needs its release.
        if (loaded_) {
            files_->release(files_->user_data, data_, size_);
        }
    }
    HostFile(const HostFile&) = delete;
    HostFile& operator=(const HostFile&) = delete;
    HostFile(HostFile&&) = delete;
    HostFile& operator=(HostFile&&) = delete;

    // Gives Error::file_read when the host cannot give the file.
    std::expected<void, Error> load(std::string_view path) noexcept {
        const void* data = nullptr;
        std::size_t size = 0;
        if (files_->load(files_->user_data, path.data(), path.size(), &data, &size) != RKAU_OK) {
            return std::unexpected(Error::file_read);
        }
        data_ = data;
        size_ = size;
        loaded_ = true;
        return {};
    }

    [[nodiscard]] std::string_view bytes() const noexcept {
        return {static_cast<const char*>(data_), size_};
    }

    // Keeps the bytes after the end of the scope. The caller gives them back
    // with the release function of the file interface.
    void keep() noexcept { loaded_ = false; }

  private:
    const rkau_file_interface* files_;
    const void* data_ = nullptr;
    std::size_t size_ = 0;
    bool loaded_ = false;
};

} // namespace rakit::audio
