// The host stream interface, with a mark while one of its callbacks runs.
#pragma once

#include "rakit_audio.h"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace rakit::audio {

// The callbacks of the host stream interface (rkau_stream_interface). The
// library calls them in the middle of a load, an update or a destroy, while
// it changes the instances and their decoders and streams: in_call() tells
// the C API functions that must not run then.
class StreamCalls {
  public:
    explicit StreamCalls(const rkau_stream_interface& host) noexcept : host_(host) {}

    // True when the host gave a stream interface.
    [[nodiscard]] bool available() const noexcept { return host_.open != nullptr; }
    // True while a callback runs.
    [[nodiscard]] bool in_call() const noexcept { return depth_ > 0; }

    [[nodiscard]] rkau_result open(std::string_view path, void** out_stream,
                                   std::uint64_t* out_size) noexcept {
        const Scope scope(depth_);
        return host_.open(host_.user_data, path.data(), path.size(), out_stream, out_size);
    }
    [[nodiscard]] rkau_result read(void* stream, std::uint64_t offset, void* buffer,
                                   std::size_t size, rkau_stream_request* request) noexcept {
        const Scope scope(depth_);
        return host_.read(host_.user_data, stream, offset, buffer, size, request);
    }
    void close(void* stream) noexcept {
        const Scope scope(depth_);
        host_.close(host_.user_data, stream);
    }

  private:
    // Counts a callback from its start to its end, also when a callback
    // runs inside another one.
    class Scope {
      public:
        explicit Scope(std::uint32_t& depth) noexcept : depth_(&depth) { ++*depth_; }
        ~Scope() { --*depth_; }
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;
        Scope(Scope&&) = delete;
        Scope& operator=(Scope&&) = delete;

      private:
        std::uint32_t* depth_;
    };

    rkau_stream_interface host_;
    std::uint32_t depth_ = 0;
};

} // namespace rakit::audio
