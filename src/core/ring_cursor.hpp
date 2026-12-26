// The reader of a stream ring: it goes through the blocks in order, and gives
// each block back for the next read of the host after its last byte.
#pragma once

#include "core/stream_ring.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace rakit::audio {

// The place in the ring of one stream. The voice of the stream uses it on the
// audio thread, and before the voice starts the game thread does. Only one of
// them at a time reads the ring.
class RingCursor {
  public:
    enum class Bytes : std::uint8_t {
        ok,
        // The host did not read the next block yet.
        late,
        // The host could not read a block.
        failed,
    };
    // Bytes from the cursor on that are next to each other in memory: the rest
    // of the block, and the next block when it is done and in the same pass.
    struct View {
        std::string_view bytes;
        bool includes_next = false;
    };

    // Goes to the byte `offset` of the block `block` of `slot`.
    void start(StreamSlot& slot, std::uint32_t block, std::uint32_t offset) noexcept {
        *this = RingCursor();
        slot_ = &slot;
        block_ = block;
        offset_ = offset;
    }

    [[nodiscard]] Bytes view(View& out) noexcept;
    // Moves over `count` bytes of the last view.
    void consume(std::size_t count) noexcept;
    // Moves over the rest of the block, which is done.
    void consume_block() noexcept;
    // True after the last byte of a pass.
    [[nodiscard]] bool at_pass_end() const noexcept;
    // True in the last block of a pass. The block must be done.
    [[nodiscard]] bool in_last_block() const noexcept { return slot_->blocks[block_].pass_end; }
    // Goes to the first byte of the next pass, from the end of this one.
    void next_pass() noexcept;
    // The byte of the file at the cursor. The block must be done.
    [[nodiscard]] std::uint64_t file_offset() const noexcept {
        return slot_->blocks[block_].file_offset + offset_;
    }

  private:
    // Lets the game thread fill the block again, and goes to the next one.
    void leave_block() noexcept;

    StreamSlot* slot_ = nullptr;
    std::uint32_t block_ = 0;
    std::uint32_t offset_ = 0;
    // The mirror has the bytes of block 0.
    bool mirror_valid_ = false;
};

} // namespace rakit::audio
