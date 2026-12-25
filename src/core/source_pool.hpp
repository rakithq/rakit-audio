#pragma once

#include "codec/mp3_stream.hpp"
#include "codec/vorbis.hpp"
#include "codec/wav_markers.hpp"
#include "core/error.hpp"
#include "core/loop_points.hpp"
#include "core/mp3_search.hpp"
#include "core/plugins.hpp"
#include "core/prepare.hpp"
#include "core/stream_calls.hpp"
#include "core/stream_ending.hpp"
#include "core/stream_places.hpp"
#include "core/stream_ring.hpp"
#include "core/stream_window.hpp"
#include "core/voice_source.hpp"
#include "core/vorbis_search.hpp"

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
    // The ring sends no reads: a search in the file uses its memory.
    bool on_hold = false;
    // The loop range is known after the header of the file.
    bool header_read = false;
    std::uint64_t loop_start = 0;
    std::uint64_t loop_end = 0;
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
    // next report_stream_problems().
    bool report_markers = false;
    codec::WavMarkerProblems marker_problems;
    // The markers did not fit in the marker memory of the stream.
    bool markers_too_large = false;

    // The steps to the frames of the play, in this order.
    enum class RangeStep : std::uint8_t {
        frames,
        loop_start,
        loop_end,
        ending,
        ending_start,
        keep_ending,
        ending_kept,
        start,
        refill,
        ready,
    };
    RangeStep range_step = RangeStep::frames;
    // The loop points of the file.
    LoopPoints file_loop;
    // The file can have a "smpl" chunk after the chunks that the read of the
    // markers has: find_loop_chunk() goes on from tail_offset.
    bool finds_loop = false;
    std::uint32_t chunks_seen = 0;
    StreamWindow chunk_window;
    // The problem with the loop points, for a warning at the next
    // report_stream_problems().
    LoopProblem loop_problem = LoopProblem::none;
    // The stream has another sample rate than the first layer of its section
    // of music, for a warning at the same time.
    bool other_layer_rate = false;
    // Why the stream cannot play, for a warning at the same time, or empty. It
    // stays after the close, with the path.
    std::string_view failure;
    // The frames that the voice plays, and the byte where it starts.
    SourceStart start;
    std::uint64_t start_byte = 0;
    // The start of the samples or of the encoded audio.
    std::uint64_t data_offset = 0;
    VorbisSearch search;

    // For an MP3 stream: the steps to its audio, before header_read.
    enum class Mp3OpenStep : std::uint8_t {
        // It can be another file.
        none,
        // The tags at the start.
        tags,
        // The first frame, right after the tags.
        first_frame,
        // The first frame at any place, as the size of a tag is wrong or other
        // bytes come first.
        scan,
        // The tags at the end.
        end_tags,
    };
    Mp3OpenStep mp3_step = Mp3OpenStep::none;
    // It starts as an MP3 file.
    bool is_mp3 = false;
    // The byte of the file at the start of the ring, and the place that the step
    // looks at.
    std::uint64_t ring_offset = 0;
    std::uint64_t mp3_offset = 0;
    codec::Mp3Start mp3_start;
    std::uint64_t mp3_end = 0;
    StreamWindow end_window;
    std::uint32_t end_tags_seen = 0;
    Mp3Search mp3_search;
    Mp3Count mp3_count;
    // The play uses places that the bit rate told.
    bool mp3_calculates = false;
    // The table that this stream fills, or null.
    StreamPlaces* counts = nullptr;
    // The table of places that the play uses until it has its range.
    StreamPlaces* uses = nullptr;
    // The ending of the loop that plays share, or null, and the byte of the
    // first frame after the ones that it has.
    StreamEnding* ending = nullptr;
    std::uint64_t ending_byte = 0;
    // Decodes the frames of the ending on the game thread.
    VoiceSource filler;
    std::uint32_t filled = 0;
    // The file for a search. It has no host before the search starts.
    StreamFile search_file;
};

// Gets a warning about the markers, the loop points or the format of the stream
// sound at `path`.
using StreamWarning = void (*)(void* user_data, std::string_view path,
                               std::string_view message) noexcept;

// The memory for the Vorbis decoder states of a stream: one after the kept
// frames of the ending and one at the loop start, which the voice uses, and two
// for the search.
[[nodiscard]] inline std::size_t stream_state_memory_size() noexcept {
    constexpr std::size_t state_count = 4;
    return state_count * codec::VorbisDecoder::state_size();
}

// The fixed-size memory of the source pool, from the host allocator.
struct SourceMemory {
    // The memory of the readers of the Vorbis and MP3 files in memory:
    // max_decoders slots of decoder_stride bytes.
    std::span<std::byte> decoders;
    std::size_t decoder_stride = 0;
    // The memory of the Vorbis decoders of the streams, one for each stream:
    // a stream has its own setup tables, as only its header tells them. Each
    // one ends with stream_state_memory_size() bytes for decoder states. An MP3
    // stream uses all of it for its decoder and its states.
    std::span<std::byte> stream_decoders;
    std::size_t stream_decoder_stride = 0;
    std::span<std::uint32_t> free_decoders;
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
    // (rkau_context_desc.max_stream_markers). `plugins` has the decoder
    // plug-ins of the streams.
    SourcePool(const SourceMemory& memory, StreamCalls& streams, std::uint32_t max_stream_markers,
               const PluginRegistry& plugins) noexcept;

    // The decoders of files in memory that voices use.
    [[nodiscard]] std::uint32_t used_decoders() const noexcept {
        return static_cast<std::uint32_t>(memory_.free_decoders.size()) - free_decoder_count_;
    }
    // The streams that plays use, also the ones that wait for their close.
    [[nodiscard]] std::uint32_t used_streams() const noexcept {
        return static_cast<std::uint32_t>(memory_.readers.size()) - free_stream_count_;
    }
    [[nodiscard]] std::uint32_t free_streams() const noexcept { return free_stream_count_; }
    // The streams that wait for the last read of the host before they close.
    [[nodiscard]] std::uint32_t closing_streams() const noexcept;
    [[nodiscard]] bool has_free_stream() const noexcept { return free_stream_count_ > 0; }
    // Takes the stream that a play of `sound` needs, if any. Gives
    // Error::pool_full when no stream is free.
    [[nodiscard]] std::expected<SourceTicket, Error> reserve(const SoundData& sound) noexcept;
    // Takes a decoder for `ticket`, for a real voice of a Vorbis or MP3 file in
    // memory, when it has none. Gives false when no decoder is free.
    [[nodiscard]] bool reserve_decoder(SourceTicket& ticket) noexcept;
    // Gives the decoder of `ticket` back, when it has one. The mixer must
    // not use it any more.
    void release_decoder(SourceTicket& ticket) noexcept;
    // Makes the source of a play ready to start: opens its stream, and gives
    // the start of its voice. With no decoder, the start of a Vorbis file
    // has no reader memory: it is for a virtual voice. A stream is ready when its
    // header is read and its first blocks are done. A start position after the
    // end of a sound with no loop gives Prepare::failed.
    [[nodiscard]] std::expected<SourceStart, Prepare>
    prepare(const SourceTicket& ticket, const SoundData& sound, const PlayRange& range) noexcept;
    // Gives back the slots of a play that ended. A stream closes when its
    // last read is done.
    void release(SourceTicket& ticket) noexcept;
    // Sends the next reads of each stream and closes the released ones.
    void update() noexcept;
    // True while the host has a read that it did not complete.
    [[nodiscard]] bool has_pending_reads() const noexcept;
    // Closes each open stream, for the destroy of the context. Call it only
    // when no read is pending.
    void close_all() noexcept;
    // Notes that the stream of `ticket` has another sample rate than the first
    // layer of its section, for the next report_stream_problems().
    void note_other_layer_rate(const SourceTicket& ticket) const noexcept {
        if (ticket.stream != SourceTicket::none) {
            memory_.readers[ticket.stream].other_layer_rate = true;
        }
    }
    // Gives the warnings about the streams that opened since the last call, and
    // about the MP3 files among them. Call it when no stream callback and no
    // change of the instances is in progress: the warning callback of the host
    // can play and stop events.
    void report_stream_problems(StreamWarning warn, void* user_data) noexcept;

  private:
    [[nodiscard]] std::expected<void, Prepare> prepare_stream(const SourceTicket& ticket,
                                                              const SoundData& sound,
                                                              const PlayRange& range) noexcept;
    [[nodiscard]] std::expected<void, Prepare> read_header(const SourceTicket& ticket,
                                                           StreamPlaces* places) const noexcept;
    // read_header() for an MP3 file: finds its audio, and reads no tag before it
    // as a whole.
    [[nodiscard]] std::expected<void, Prepare> open_mp3(const SourceTicket& ticket,
                                                        StreamPlaces* places) const noexcept;
    // The bytes that the ring has of an MP3 file before its audio is known,
    // without the tags at the end of the file.
    struct Mp3Bytes {
        std::string_view bytes;
        // The byte of the file after them.
        std::uint64_t end = 0;
        // The ring has the end of the file.
        bool has_end = false;
    };
    [[nodiscard]] static std::expected<Mp3Bytes, Prepare>
    mp3_bytes(const StreamSlot& slot, const StreamReader& reader) noexcept;
    // The steps of open_mp3(): the end of the tags at the start, the first frame,
    // and the start of the tags at the end.
    [[nodiscard]] std::expected<void, Prepare> pass_mp3_tags(StreamSlot& slot, StreamReader& reader,
                                                             const Mp3Bytes& ring) const noexcept;
    [[nodiscard]] std::expected<void, Prepare>
    find_mp3_audio(StreamSlot& slot, StreamReader& reader, const Mp3Bytes& ring) const noexcept;
    [[nodiscard]] std::expected<void, Prepare> find_mp3_end(StreamSlot& slot,
                                                            StreamReader& reader) const noexcept;
    // Lets the ring start at the byte `offset` of the file. Gives Prepare::wait
    // until the next update.
    [[nodiscard]] std::unexpected<Prepare> move_ring(StreamSlot& slot, StreamReader& reader,
                                                     std::uint64_t offset) const noexcept;
    // Reads the markers and the loop points of a WAV stream: sends the read of
    // the chunks after its samples, and makes the markers when it is done.
    // Gives Prepare::wait while the read is pending.
    [[nodiscard]] std::expected<void, Prepare> read_chunks(const SourceTicket& ticket,
                                                           const PlayRange& range) noexcept;
    // Keeps the ring free for a search in the file. Gives Prepare::wait while
    // the host uses a block.
    [[nodiscard]] std::expected<void, Prepare> hold_ring(StreamSlot& slot,
                                                         StreamReader& reader) const noexcept;
    // Finds the "smpl" chunk after a large chunk of a WAV stream.
    [[nodiscard]] std::expected<void, Prepare> find_loop_chunk(StreamSlot& slot,
                                                               StreamReader& reader) const noexcept;
    // Makes the markers of a WAV stream from its chunks.
    void make_markers(const codec::WavMarkerChunks& chunks, StreamSlot& slot,
                      StreamReader& reader) const noexcept;
    // Makes the ring start at the first frame of the play and go back at its
    // loop points. Gives Prepare::wait while the search for them reads.
    [[nodiscard]] std::expected<void, Prepare> prepare_range(const SourceTicket& ticket,
                                                             const PlayRange& range) noexcept;
    // The steps of prepare_range(): the frames of the play, and their bytes in
    // an Ogg Vorbis file or in another file.
    [[nodiscard]] std::expected<void, Prepare> find_frames(const SourceTicket& ticket,
                                                           const PlayRange& range) noexcept;
    // prepare_range() up to the start of the ring.
    [[nodiscard]] std::expected<void, Prepare> find_range(const SourceTicket& ticket,
                                                          const PlayRange& range) noexcept;
    // The last step of find_range(): the ring goes on, or it starts again at the
    // first frame.
    [[nodiscard]] std::expected<void, Prepare> start_range(const SourceTicket& ticket) noexcept;
    // The steps for a file that does not tell the bytes of its frames: Ogg
    // Vorbis and MP3.
    [[nodiscard]] std::expected<void, Prepare>
    find_packed_loop(const SourceTicket& ticket) noexcept;
    [[nodiscard]] std::expected<void, Prepare>
    find_packed_start(const SourceTicket& ticket) noexcept;
    // The place for a decode from `frame`. The state of the decoder there goes
    // into `state`, unless that is empty.
    [[nodiscard]] std::expected<StreamPlace, Prepare>
    find_place(const SourceTicket& ticket, std::uint64_t frame,
               std::span<std::byte> state) const noexcept;
    // The same with the state in the decoder of the stream.
    [[nodiscard]] std::expected<StreamPlace, Prepare>
    find_start_place(const SourceTicket& ticket, std::uint64_t frame) noexcept;
    // find_frames() for an MP3 file. It counts the frames of the file when only
    // that tells the frames of a loop.
    [[nodiscard]] std::expected<void, Prepare> find_mp3_frames(const SourceTicket& ticket,
                                                               const PlayRange& range) noexcept;
    [[nodiscard]] std::expected<void, Prepare> count_mp3(const SourceTicket& ticket,
                                                         std::uint64_t packet) noexcept;
    [[nodiscard]] static std::expected<void, Prepare> find_loop(StreamSlot& slot,
                                                                StreamReader& reader) noexcept;
    static void find_start(StreamSlot& slot, StreamReader& reader) noexcept;
    // Finds the ending of the loop, and gets its first frames into memory when
    // no play did it before. Gives Prepare::wait while it reads.
    [[nodiscard]] std::expected<void, Prepare> prepare_ending(const SourceTicket& ticket) noexcept;
    // prepare_ending(), up to the end of the reads.
    [[nodiscard]] std::expected<void, Prepare> read_ending(const SourceTicket& ticket) noexcept;
    // The steps of read_ending(): the byte after the kept frames, the start of
    // the ring at the ending, and its frames.
    [[nodiscard]] std::expected<void, Prepare> find_ending(const SourceTicket& ticket) noexcept;
    [[nodiscard]] std::expected<void, Prepare> start_keep(const SourceTicket& ticket) noexcept;
    [[nodiscard]] std::expected<void, Prepare> keep_ending(const SourceTicket& ticket) noexcept;
    // The decoder state with the index `index` of a stream: see
    // stream_state_memory_size().
    [[nodiscard]] std::span<std::byte> state_of(std::uint32_t stream,
                                                std::size_t index) const noexcept;
    [[nodiscard]] std::span<std::byte> decoder_memory_of(std::uint32_t stream) const noexcept {
        return memory_.stream_decoders.subspan(std::size_t{stream} * memory_.stream_decoder_stride,
                                               memory_.stream_decoder_stride);
    }
    void close(std::uint32_t stream) noexcept;

    SourceMemory memory_;
    StreamCalls* host_;
    const PluginRegistry* plugins_;
    std::uint32_t free_decoder_count_ = 0;
    std::uint32_t first_free_stream_ = SourceTicket::none;
    std::uint32_t free_stream_count_ = 0;
    std::uint32_t max_stream_markers_ = 0;
};

} // namespace rakit::audio
