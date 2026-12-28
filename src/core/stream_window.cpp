#include "core/stream_window.hpp"

#include "core/prepare.hpp"
#include "core/stream_ring.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio {

std::expected<std::string_view, Prepare>
StreamWindow::get(const StreamFile& file, std::uint64_t offset, std::size_t size) noexcept {
    const std::span<std::byte> memory = file.memory.empty() ? file.slot->ring : file.memory;
    StreamBlock& request = file.slot->tail;
    for (;;) {
        const std::uint64_t state = request.state.load(std::memory_order_acquire);
        const std::uint64_t phase = state & block_state::phase_mask;
        if (phase == block_state::requested) {
            return std::unexpected(Prepare::wait);
        }
        request.state.store(block_state::empty, std::memory_order_relaxed);
        if (phase == block_state::failed ||
            (phase == block_state::done && (state & block_state::size_mask) != request.requested)) {
            return std::unexpected(Prepare::failed);
        }
        if (phase == block_state::done) {
            size_ += request.requested;
        }
        const std::uint64_t rest = file.size - std::min(offset, file.size);
        const std::uint64_t needed = std::min<std::uint64_t>(size, rest);
        if (offset < file.front.size() && needed <= file.front.size() - offset) {
            return file.front.substr(static_cast<std::size_t>(offset));
        }
        if (offset < offset_ || offset > offset_ + size_) {
            offset_ = offset;
            size_ = 0;
        }
        const auto before = static_cast<std::size_t>(offset - offset_);
        const std::size_t have = size_ - before;
        if (have >= needed) {
            return std::string_view(reinterpret_cast<const char*>(memory.data()) + before, have);
        }
        if (memory.size() - size_ < file.slot->block_size && before > 0) {
            // Make room: the caller does not need the bytes before `offset`.
            std::memmove(memory.data(), memory.data() + before, have);
            offset_ = offset;
            size_ = have;
        }
        const std::uint64_t next = offset_ + size_;
        const auto wanted = static_cast<std::uint32_t>(std::min({
            std::uint64_t{file.slot->block_size},
            file.size - next,
            std::uint64_t{memory.size() - size_},
        }));
        if (wanted == 0) {
            return std::unexpected(Prepare::failed);
        }
        request.file_offset = next;
        request.requested = wanted;
        request.pass_end = false;
        request.state.store(block_state::requested, std::memory_order_release);
        if (file.host->read(file.stream, next, memory.data() + size_, wanted,
                            reinterpret_cast<rkau_stream_request*>(&request.state)) != RKAU_OK) {
            // The host takes no read now: try again at the next update.
            request.state.store(block_state::empty, std::memory_order_relaxed);
            return std::unexpected(Prepare::wait);
        }
        // A host can complete the read inside the call.
    }
}

} // namespace rakit::audio
