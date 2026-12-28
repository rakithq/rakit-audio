// The ring of blocks of one stream: memory that the host fills with
// asynchronous reads and the audio thread decodes from
// (docs/adr/0005-two-thread-roles-and-lock-free-shared-state.md).
#pragma once

#include "codec/mp3_stream.hpp"
#include "codec/vorbis.hpp"
#include "codec/wav.hpp"
#include "core/error.hpp"
#include "core/markers.hpp"
#include "core/plugins.hpp"
#include "core/stream_ending.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

namespace rakit::audio {

// The values of StreamBlock::state. A done block has its size in the low 32
// bits.
namespace block_state {
constexpr unsigned phase_shift = 62;
constexpr std::uint64_t empty = 0;
constexpr std::uint64_t requested = std::uint64_t{1} << phase_shift;
constexpr std::uint64_t done = std::uint64_t{2} << phase_shift;
constexpr std::uint64_t failed = std::uint64_t{3} << phase_shift;
constexpr std::uint64_t phase_mask = std::uint64_t{3} << phase_shift;
constexpr std::uint64_t size_mask = 0xFFFFFFFFU;
} // namespace block_state

// One block of a ring. The rkau_stream_request of the C API points to its
// state.
struct StreamBlock {
    // Empty: the game thread can request it. Requested: the host reads into
    // it. Done or failed: the host completed the read
    // (complete_stream_read()), and the audio thread can use it, or the game
    // thread before the voice starts, to count MP3 frames. The one that uses
    // the block makes it empty again.
    std::atomic<std::uint64_t> state{block_state::empty};
    // The game thread writes these before the request. The audio thread
    // reads them after it sees the block done: the read and its completion
    // order the two.
    std::uint64_t file_offset = 0;
    std::uint32_t requested = 0;
    // The block ends a pass through the file: the next block starts the
    // file again at the loop start, or there is no next block.
    bool pass_end = false;
};

static_assert(std::atomic<std::uint64_t>::is_always_lock_free);

// Completes the request of a block (rkau_stream_read_complete). Any thread
// can call it. It only sets the state, with one atomic operation. Gives
// Error::invalid_argument when the block has no request that waits.
[[nodiscard]] inline std::expected<void, Error>
complete_stream_read(std::atomic<std::uint64_t>& state, bool succeeded, std::size_t size) noexcept {
    std::uint64_t expected = block_state::requested;
    const std::uint64_t result =
        succeeded ? block_state::done | std::min<std::uint64_t>(size, block_state::size_mask)
                  : block_state::failed;
    if (!state.compare_exchange_strong(expected, result, std::memory_order_acq_rel,
                                       std::memory_order_relaxed)) {
        return std::unexpected(Error::invalid_argument);
    }
    return {};
}

enum class StreamFormat : std::uint8_t {
    wav,
    vorbis,
    // A file of a decoder plug-in.
    plugin,
    mp3,
};

// Who uses the ring of a stream that goes from its loop to its ending.
enum class RingUse : std::uint8_t {
    // The voice plays its loop from the ring.
    loop,
    // The voice left the loop, and does not use the ring: the game thread can
    // fill it again.
    left,
    // The ring starts with the frames after StreamEnding.
    ending,
};
static_assert(std::atomic<RingUse>::is_always_lock_free);

// One stream: its ring and the state of its reads. The memory is fixed at
// context create.
struct StreamSlot {
    // block_count blocks of block_size bytes, then one more block_size
    // bytes: the mirror, where the audio thread copies block 0 when a packet
    // goes past the last block.
    std::span<std::byte> ring;
    std::span<StreamBlock> blocks;
    std::uint32_t block_size = 0;

    // The game thread sets these before the start command of the voice, and
    // does not change them while the voice plays.
    StreamFormat format = StreamFormat::wav;
    codec::WavFormat wav;
    // The file offset after the last whole frame of WAV samples, or after the
    // samples of IMA ADPCM or the encoded audio of an MP3 file or of a decoder
    // plug-in.
    std::uint64_t data_end = 0;
    // The frames of WAV samples in one pass, or of an MP3 file or a decoder
    // plug-in (0 when it does not tell them).
    std::uint64_t frame_count = 0;
    // The decoder plug-in, and what it told about the file. The voice
    // memory is the decoder memory of the stream.
    const DecoderType* plugin = nullptr;
    rkau_decoder_info plugin_info{};
    std::span<std::byte> plugin_memory;
    codec::VorbisDecoder decoder;
    codec::Mp3StreamDecoder mp3;
    // Where the voice starts to read: the block and the offset in it.
    std::uint32_t start_block = 0;
    std::uint32_t start_offset = 0;
    // The frames from there that the voice drops, and the ones that it drops
    // at the start of each later pass.
    std::uint64_t start_skip = 0;
    std::uint64_t loop_skip = 0;
    // The state of the Vorbis or MP3 decoder at the start of a later pass.
    // Empty when that is the start of the audio.
    std::span<const std::byte> loop_state;
    // The ending after the loop: its start in memory (null when it is not
    // there), whether the ring has frames after that, and the first of them,
    // with the frames to drop and the decoder state as for a later pass.
    const StreamEnding* ending = nullptr;
    bool ending_goes_on = false;
    std::uint64_t ending_frame = 0;
    std::uint64_t ending_skip = 0;
    std::span<const std::byte> ending_state;
    std::atomic<RingUse> ring_use{RingUse::loop};
    std::uint32_t channel_count = 0;
    std::uint32_t sample_rate = 0;

    // The read of the chunks after the samples of a WAV stream, for its
    // markers and loop points, and the reads of a search in the file
    // (StreamWindow), with the state of a block. Only the game thread uses it.
    StreamBlock tail;
    // block_size bytes for that read, then the memory of the markers. Empty
    // when the context gives no marker notifications.
    std::span<std::byte> marker_memory;
    std::span<const MarkerPoint> markers;
};

// The marker memory of one stream (rkau_context_desc.max_stream_markers):
// one block for the read of the chunks after the samples, one block for the
// names and the work memory, and 256 bytes for each marker.
[[nodiscard]] constexpr std::size_t stream_marker_memory_size(std::uint32_t block_size,
                                                              std::uint32_t max_markers) noexcept {
    constexpr std::size_t bytes_per_marker = 256;
    return (std::size_t{block_size} * 2) + (bytes_per_marker * max_markers);
}

} // namespace rakit::audio
