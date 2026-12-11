#pragma once

#include "core/error.hpp"
#include "core/stream_ring.hpp"
#include "core/voice_source.hpp"
#include "rakit_audio.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

namespace rakit::audio {

// The decoder and stream slots that one play uses.
struct SourceTicket {
    static constexpr std::uint32_t none = 0xFFFFFFFFU;
    std::uint32_t decoder = none;
    std::uint32_t stream = none;
};

// Why a source is not ready to start.
enum class Prepare : std::uint8_t {
    // A stream waits for its first blocks.
    wait,
    // The sound cannot play.
    failed,
};

// The state of the reads of one stream. Only the game thread uses it.
struct StreamReader {
    enum class Phase : std::uint8_t { free, reserved, opening, playing, closing };
    Phase phase = Phase::free;
    void* host_stream = nullptr;
    std::uint64_t file_size = 0;
    // The ring block and the file range of the next read.
    std::uint32_t next_block = 0;
    std::uint64_t next_offset = 0;
    std::uint64_t pass_end = 0;
    bool loop = false;
    // The loop range is known after the header of the file.
    bool header_read = false;
    std::uint64_t loop_start = 0;
    std::uint64_t loop_end = 0;
    std::uint32_t next_free = 0;
};

// The fixed-size memory of the source pool, from the host allocator.
struct SourceMemory {
    // max_decoders slots of decoder_stride bytes.
    std::span<std::byte> decoders;
    std::size_t decoder_stride = 0;
    std::span<std::uint32_t> free_decoders;
    std::span<StreamSlot> streams;
    std::span<StreamReader> readers;
};

// The decoders and the streams of the voices, on the game thread: it opens
// decoders and streams before a voice starts (the setup work stays off the
// audio thread), sends the reads of the streams, and closes them after their
// voices finished.
class SourcePool {
  public:
    SourcePool(const SourceMemory& memory, const rkau_stream_interface& streams) noexcept;

    // Takes the slots that a play of `sound` needs. Gives Error::pool_full
    // when no decoder or no stream is free.
    [[nodiscard]] std::expected<SourceTicket, Error> reserve(const SoundData& sound) noexcept;
    // Makes the source of a play ready to start: opens its decoder or its
    // stream, and gives the start of its voice. A stream is ready when its
    // header is read and its first blocks are done.
    [[nodiscard]] std::expected<SourceStart, Prepare>
    prepare(const SourceTicket& ticket, const SoundData& sound, bool loop) noexcept;
    // Gives back the slots of a play that ended. A stream closes when its
    // last read is done.
    void release(const SourceTicket& ticket) noexcept;
    // Sends the next reads of each stream and closes the released ones.
    void update() noexcept;
    // True while the host has a read that it did not complete.
    [[nodiscard]] bool has_pending_reads() const noexcept;
    // Closes each open stream, for the destroy of the context. Call it only
    // when no read is pending.
    void close_all() noexcept;

  private:
    [[nodiscard]] std::span<std::byte> decoder_memory(std::uint32_t decoder) const noexcept;
    [[nodiscard]] std::expected<void, Prepare>
    prepare_stream(const SourceTicket& ticket, const SoundData& sound, bool loop) noexcept;
    [[nodiscard]] std::expected<void, Prepare> read_header(const SourceTicket& ticket) noexcept;
    void close(std::uint32_t stream) noexcept;

    SourceMemory memory_;
    rkau_stream_interface host_;
    std::uint32_t free_decoder_count_ = 0;
    std::uint32_t first_free_stream_ = SourceTicket::none;
};

} // namespace rakit::audio
