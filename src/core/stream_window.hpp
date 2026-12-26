// A window into the file of a stream, for the game thread before the voice of
// the stream starts. It uses the memory of the ring, and one read at a time.
#pragma once

#include "core/prepare.hpp"
#include "core/stream_calls.hpp"
#include "core/stream_ring.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio {

// The file of a stream, and the slot whose ring memory the window uses.
struct StreamFile {
    StreamCalls* host = nullptr;
    void* stream = nullptr;
    StreamSlot* slot = nullptr;
    std::uint64_t size = 0;
    // Other memory than the ring, or empty.
    std::span<std::byte> memory;
    // With `memory`: the first bytes of the file, which the ring has. The window
    // does not read them again.
    std::string_view front;
};

// A place where a decoder can go on: the byte of a packet and the frames to
// drop from there. The decoder needs its state at that place too.
struct StreamPlace {
    std::uint64_t offset = 0;
    std::uint64_t skip = 0;
    // The byte after the packet that has the frame.
    std::uint64_t end = 0;
};

class StreamWindow {
  public:
    // The ring has the first `size` bytes of the file.
    void start(std::size_t size) noexcept {
        offset_ = 0;
        size_ = size;
    }

    // The bytes of the file from `offset` on that the window has: at least
    // `size` bytes, or all to the end of the file. Gives Prepare::wait while
    // the host reads them: call it again with the same values at the next
    // update. Gives Prepare::failed for a failed read, and for more bytes than
    // the ring has. The bytes stay valid until the next call.
    [[nodiscard]] std::expected<std::string_view, Prepare>
    get(const StreamFile& file, std::uint64_t offset, std::size_t size) noexcept;

  private:
    // The ring has the bytes of the file from offset_ on.
    std::uint64_t offset_ = 0;
    std::size_t size_ = 0;
};

} // namespace rakit::audio
