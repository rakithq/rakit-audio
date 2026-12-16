#pragma once

#include "codec/wav_markers.hpp"
#include "core/error.hpp"
#include "core/mixer.hpp"
#include "core/stream_calls.hpp"
#include "core/stream_ring.hpp"
#include "core/voice_source.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio {

// The decoder or stream slot that one play uses.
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

// A decoder or a stream whose play ended while the mixer can still use it:
// the voice of the play went to another instance, and the mixer plays the
// old sound until the start of the new one. It is free when the voice
// finished the old start, or applied a later start.
struct Retired {
    bool retired = false;
    std::uint32_t voice = 0;
    std::uint32_t start_number = 0;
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
    Retired retired;
    std::uint32_t next_free = 0;
    // The path of the sound, for the warnings about its markers.
    std::string_view path;
    // The file offset of the chunks after the samples of a WAV stream, and
    // the size of the header (up to the samples).
    std::uint64_t tail_offset = 0;
    std::uint64_t header_size = 0;
    // The markers of the stream are read (or it has none).
    bool markers_read = false;
    // What the markers had that the author must know, for a warning at the
    // next report_marker_problems().
    bool report_markers = false;
    codec::WavMarkerProblems marker_problems;
    // The markers did not fit in the marker memory of the stream.
    bool markers_too_large = false;
};

// Gets a warning about the markers of the stream sound at `path`.
using StreamWarning = void (*)(void* user_data, std::string_view path,
                               std::string_view message) noexcept;

// The fixed-size memory of the source pool, from the host allocator.
struct SourceMemory {
    // The memory of the readers of the Vorbis files in memory: max_decoders
    // slots of decoder_stride bytes.
    std::span<std::byte> decoders;
    std::size_t decoder_stride = 0;
    // The memory of the Vorbis decoders of the streams, one for each stream:
    // a stream has its own setup tables, as only its header tells them.
    std::span<std::byte> stream_decoders;
    std::size_t stream_decoder_stride = 0;
    std::span<std::uint32_t> free_decoders;
    // One for each decoder.
    std::span<Retired> retired_decoders;
    std::span<StreamSlot> streams;
    std::span<StreamReader> readers;
};

// The decoders and the streams of the voices, on the game thread: it opens
// streams before a voice starts (the setup work stays off the audio
// thread), sends the reads of the streams, and closes them after their
// voices finished.
class SourcePool {
  public:
    // `max_stream_markers` is the most markers of one stream
    // (rkau_context_desc.max_stream_markers).
    SourcePool(const SourceMemory& memory, StreamCalls& streams, std::span<const VoiceSlot> voices,
               std::uint32_t max_stream_markers) noexcept;

    // True when a decoder is free or `decoder` is false, and a stream is
    // free or `stream` is false.
    [[nodiscard]] bool can_reserve(bool decoder, bool stream) const noexcept;
    // Takes the slots that a play of `sound` needs. Gives Error::pool_full
    // when no decoder or no stream is free.
    [[nodiscard]] std::expected<SourceTicket, Error> reserve(const SoundData& sound) noexcept;
    // Makes the source of a play ready to start: opens its stream, and gives
    // the start of its voice. A stream is ready when its
    // header is read and its first blocks are done.
    [[nodiscard]] std::expected<SourceStart, Prepare>
    prepare(const SourceTicket& ticket, const SoundData& sound, bool loop) noexcept;
    // Gives back the slots of a play that ended. A stream closes when its
    // last read is done.
    void release(const SourceTicket& ticket) noexcept;
    // Gives back the slots of a play that ended while the mixer can still
    // use them on `voice` (see Retired): at an update after the voice is
    // done with `start_number`.
    void retire(const SourceTicket& ticket, std::uint32_t voice,
                std::uint32_t start_number) noexcept;
    // Gives back the retired slots that the mixer no longer uses, sends the
    // next reads of each stream and closes the released ones.
    void update() noexcept;
    // True while the host has a read that it did not complete.
    [[nodiscard]] bool has_pending_reads() const noexcept;
    // Closes each open stream, for the destroy of the context. Call it only
    // when no read is pending.
    void close_all() noexcept;
    // Gives the warnings about the markers of the streams that opened since
    // the last call. Call it when no stream callback and no change of the
    // instances is in progress: the warning callback of the host can play
    // and stop events.
    void report_marker_problems(StreamWarning warn, void* user_data) noexcept;

  private:
    [[nodiscard]] std::expected<void, Prepare>
    prepare_stream(const SourceTicket& ticket, const SoundData& sound, bool loop) noexcept;
    [[nodiscard]] std::expected<void, Prepare>
    read_header(const SourceTicket& ticket) const noexcept;
    // Reads the markers of a WAV stream: sends the read of the chunks after
    // its samples, and makes the markers when it is done. Gives
    // Prepare::wait while the read is pending.
    [[nodiscard]] std::expected<void, Prepare> read_markers(const SourceTicket& ticket) noexcept;
    void close(std::uint32_t stream) noexcept;
    // True when `voice` finished `retired.start_number`, or started later.
    [[nodiscard]] bool voice_is_done(const Retired& retired) const noexcept;

    SourceMemory memory_;
    StreamCalls* host_;
    std::span<const VoiceSlot> voices_;
    std::uint32_t free_decoder_count_ = 0;
    std::uint32_t first_free_stream_ = SourceTicket::none;
    std::uint32_t max_stream_markers_ = 0;
};

} // namespace rakit::audio
