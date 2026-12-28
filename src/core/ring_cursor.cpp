#include "core/ring_cursor.hpp"

#include "core/stream_ring.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace rakit::audio {

RingCursor::Bytes RingCursor::view(View& out) noexcept {
    const StreamBlock& block = slot_->blocks[block_];
    const std::uint64_t state = block.state.load(std::memory_order_acquire);
    const std::uint64_t phase = state & block_state::phase_mask;
    if (phase == block_state::failed) {
        return Bytes::failed;
    }
    if (phase != block_state::done) {
        return Bytes::late;
    }
    const std::uint64_t size = state & block_state::size_mask;
    if (size != block.requested) {
        // A short read in the middle of the file: the host could not read it.
        return Bytes::failed;
    }
    const std::size_t block_size = slot_->block_size;
    std::byte* block_start = slot_->ring.data() + (std::size_t{block_} * block_size);
    const char* const data = reinterpret_cast<const char*>(block_start) + offset_;
    const std::size_t rest = static_cast<std::size_t>(size) - offset_;
    out = View{.bytes = std::string_view(data, rest), .includes_next = false};
    if (block.pass_end) {
        return Bytes::ok;
    }
    // A block that does not end a pass is full, so the next block follows
    // it in memory: right after it, or in the mirror after the last block.
    const auto next_index = static_cast<std::uint32_t>((block_ + 1) % slot_->blocks.size());
    const StreamBlock& next = slot_->blocks[next_index];
    const std::uint64_t next_state = next.state.load(std::memory_order_acquire);
    const std::uint64_t next_phase = next_state & block_state::phase_mask;
    if (next_phase == block_state::failed) {
        return Bytes::failed;
    }
    if (next_phase != block_state::done) {
        return Bytes::ok;
    }
    const std::uint64_t next_size = next_state & block_state::size_mask;
    if (next_size != next.requested) {
        return Bytes::failed;
    }
    if (next_index == 0 && !mirror_valid_) {
        std::memcpy(block_start + block_size, slot_->ring.data(), next_size);
        mirror_valid_ = true;
    }
    out.bytes = std::string_view(data, rest + static_cast<std::size_t>(next_size));
    out.includes_next = true;
    return Bytes::ok;
}

void RingCursor::consume(std::size_t count) noexcept {
    std::size_t offset = offset_ + count;
    for (;;) {
        const StreamBlock& block = slot_->blocks[block_];
        // The fields of a block that is not done belong to the game thread.
        const std::uint64_t state = block.state.load(std::memory_order_acquire);
        if ((state & block_state::phase_mask) != block_state::done) {
            break;
        }
        const auto size = static_cast<std::uint32_t>(state & block_state::size_mask);
        if (offset < size || block.pass_end) {
            break;
        }
        offset -= size;
        leave_block();
    }
    offset_ = static_cast<std::uint32_t>(offset);
}

void RingCursor::consume_block() noexcept {
    const auto size = static_cast<std::uint32_t>(
        slot_->blocks[block_].state.load(std::memory_order_relaxed) & block_state::size_mask);
    consume(size - offset_);
}

bool RingCursor::at_pass_end() const noexcept {
    const StreamBlock& block = slot_->blocks[block_];
    const std::uint64_t state = block.state.load(std::memory_order_acquire);
    if ((state & block_state::phase_mask) != block_state::done) {
        return false;
    }
    return block.pass_end && offset_ >= (state & block_state::size_mask);
}

void RingCursor::next_pass() noexcept {
    leave_block();
    offset_ = 0;
}

void RingCursor::leave_block() noexcept {
    slot_->blocks[block_].state.store(block_state::empty, std::memory_order_release);
    if (block_ + 1 == slot_->blocks.size()) {
        mirror_valid_ = false;
    }
    block_ = static_cast<std::uint32_t>((block_ + 1) % slot_->blocks.size());
}

} // namespace rakit::audio
