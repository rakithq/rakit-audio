#include "core/source_pool.hpp"

#include "codec/vorbis.hpp"
#include "codec/wav.hpp"
#include "codec/wav_markers.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/markers.hpp"
#include "core/mixer.hpp"
#include "core/stream_calls.hpp"
#include "core/stream_ring.hpp"
#include "core/voice_source.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio {
namespace {

rkau_stream_request* request_of(StreamBlock& block) noexcept {
    return reinterpret_cast<rkau_stream_request*>(&block.state);
}

std::uint64_t phase_of(const StreamBlock& block) noexcept {
    return block.state.load(std::memory_order_acquire) & block_state::phase_mask;
}

bool has_request(const StreamSlot& slot) noexcept {
    return phase_of(slot.tail) == block_state::requested ||
           std::ranges::any_of(slot.blocks, [](const StreamBlock& block) noexcept {
               return phase_of(block) == block_state::requested;
           });
}

// Memory for the markers of one stream: each allocation takes the next
// bytes, and a release gives nothing back. The markers stay until the next
// open of the stream makes new ones from the start of the memory.
struct MarkerArena {
    std::span<std::byte> memory;
    std::size_t used = 0;

    static void* allocate(void* user_data, std::size_t size, std::size_t alignment,
                          rkau_memory_tag /*tag*/) noexcept {
        auto& self = *static_cast<MarkerArena*>(user_data);
        const auto address = reinterpret_cast<std::uintptr_t>(self.memory.data()) + self.used;
        const std::size_t padding = (alignment - (address % alignment)) % alignment;
        if (padding > self.memory.size() - self.used ||
            size > self.memory.size() - self.used - padding) {
            return nullptr;
        }
        void* block = self.memory.data() + self.used + padding;
        self.used += padding + size;
        return block;
    }
    static void deallocate(void* /*user_data*/, void* /*memory*/, std::size_t /*size*/,
                           std::size_t /*alignment*/, rkau_memory_tag /*tag*/) noexcept {}
};

// The bytes of the start of a file in a ring: the done blocks from block 0
// on. Before the header is read, the ring holds only the first pass, in
// order. Gives Prepare::failed for a failed read.
std::expected<std::size_t, Prepare> done_prefix(const StreamSlot& slot) noexcept {
    std::size_t prefix = 0;
    for (const StreamBlock& block : slot.blocks) {
        const std::uint64_t state = block.state.load(std::memory_order_acquire);
        const std::uint64_t phase = state & block_state::phase_mask;
        if (phase == block_state::failed) {
            return std::unexpected(Prepare::failed);
        }
        if (phase != block_state::done) {
            break;
        }
        if ((state & block_state::size_mask) != block.requested) {
            return std::unexpected(Prepare::failed);
        }
        prefix += block.requested;
        if (block.pass_end) {
            break;
        }
    }
    return prefix;
}

// Opens the decoder of a Vorbis stream from the start of its file, and gives
// the size of the headers. Gives Prepare::wait when the headers need more
// bytes.
std::expected<std::uint64_t, Prepare> read_vorbis_header(std::string_view bytes,
                                                         std::span<std::byte> memory,
                                                         StreamSlot& slot,
                                                         StreamReader& reader) noexcept {
    const std::expected<codec::VorbisDecoder, codec::VorbisFailure> decoder =
        codec::VorbisDecoder::open(memory, bytes);
    if (!decoder) {
        return std::unexpected(decoder.error().need_more_data ? Prepare::wait : Prepare::failed);
    }
    slot.format = StreamFormat::vorbis;
    slot.decoder = *decoder;
    slot.channel_count = decoder->channel_count();
    slot.sample_rate = decoder->sample_rate();
    reader.loop_start = decoder->header_size();
    reader.loop_end = reader.file_size;
    return decoder->header_size();
}

// Reads the chunks of a WAV stream up to its samples, and gives the offset
// of the samples. Gives Prepare::wait when the chunks need more bytes.
std::expected<std::uint64_t, Prepare> read_wav_header(std::string_view bytes, StreamSlot& slot,
                                                      StreamReader& reader) noexcept {
    const std::expected<codec::WavLayout, codec::WavFailure> layout =
        codec::read_wav_layout(bytes, reader.file_size);
    if (!layout) {
        return std::unexpected(layout.error().need_more_data ? Prepare::wait : Prepare::failed);
    }
    const codec::WavFormat& format = layout->format;
    // The data chunk can claim more bytes than the file has.
    const std::uint64_t data_size =
        std::min(layout->data_size,
                 reader.file_size - std::min<std::uint64_t>(layout->data_offset, reader.file_size));
    slot.format = StreamFormat::wav;
    slot.wav = format;
    slot.frame_count = codec::wav_frame_count(*layout, data_size);
    // IMA ADPCM can end with a part of a block.
    slot.data_end =
        layout->data_offset + (format.code == codec::wav_format_ima_adpcm
                                   ? data_size
                                   : data_size / format.block_align * format.block_align);
    slot.channel_count = format.channel_count;
    slot.sample_rate = format.sample_rate;
    reader.loop_start = layout->data_offset;
    reader.loop_end = slot.data_end;
    // Chunks after the samples start after the full data chunk and its
    // padding byte.
    reader.header_size = layout->data_offset;
    reader.tail_offset = layout->data_offset + layout->data_size + (layout->data_size % 2);
    return layout->data_offset;
}

// Sends reads into the empty blocks of a stream, in ring order, until a
// block is not empty, the file has no more bytes, or the host takes no more
// reads.
void send_reads(StreamCalls& host, const StreamSlot& slot, StreamReader& reader) noexcept {
    for (;;) {
        StreamBlock& block = slot.blocks[reader.next_block];
        if (phase_of(block) != block_state::empty) {
            return;
        }
        if (reader.next_offset >= reader.pass_end) {
            // The next pass starts at the loop start, which the header
            // gives: the loop range is empty until the header is read.
            if (!reader.loop || reader.loop_start >= reader.loop_end) {
                return;
            }
            reader.next_offset = reader.loop_start;
            reader.pass_end = reader.loop_end;
        }
        const auto size = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(slot.block_size, reader.pass_end - reader.next_offset));
        block.file_offset = reader.next_offset;
        block.requested = size;
        block.pass_end = reader.next_offset + size == reader.pass_end;
        block.state.store(block_state::requested, std::memory_order_release);
        std::byte* buffer = slot.ring.data() + (std::size_t{reader.next_block} * slot.block_size);
        if (host.read(reader.host_stream, reader.next_offset, buffer, size, request_of(block)) !=
            RKAU_OK) {
            // The host takes no read now: try again at the next update.
            block.state.store(block_state::empty, std::memory_order_relaxed);
            return;
        }
        reader.next_offset += size;
        reader.next_block =
            static_cast<std::uint32_t>((reader.next_block + 1) % slot.blocks.size());
    }
}

} // namespace

SourcePool::SourcePool(const SourceMemory& memory, StreamCalls& streams,
                       std::span<const VoiceSlot> voices, std::uint32_t max_stream_markers) noexcept
    : memory_(memory), host_(&streams), voices_(voices), max_stream_markers_(max_stream_markers) {
    // Free lists that give the lowest index first.
    for (std::size_t index = memory_.free_decoders.size(); index-- > 0;) {
        memory_.free_decoders[free_decoder_count_++] = static_cast<std::uint32_t>(index);
    }
    for (std::size_t index = memory_.readers.size(); index-- > 0;) {
        memory_.readers[index].next_free = first_free_stream_;
        first_free_stream_ = static_cast<std::uint32_t>(index);
    }
}

std::span<std::byte> SourcePool::decoder_memory(std::uint32_t decoder) const noexcept {
    return memory_.decoders.subspan(std::size_t{decoder} * memory_.decoder_stride,
                                    memory_.decoder_stride);
}

bool SourcePool::can_reserve(bool decoder, bool stream) const noexcept {
    return (!decoder || free_decoder_count_ > 0) &&
           (!stream || first_free_stream_ != SourceTicket::none);
}

std::expected<SourceTicket, Error> SourcePool::reserve(const SoundData& sound) noexcept {
    SourceTicket ticket;
    if (!needs_decoder(sound.kind)) {
        return ticket;
    }
    // A stream gets a decoder too: its format is known only after its first
    // block.
    if (free_decoder_count_ == 0 ||
        (sound.kind == SourceKind::stream && first_free_stream_ == SourceTicket::none)) {
        return std::unexpected(Error::pool_full);
    }
    ticket.decoder = memory_.free_decoders[--free_decoder_count_];
    if (sound.kind == SourceKind::stream) {
        ticket.stream = first_free_stream_;
        StreamReader& reader = memory_.readers[ticket.stream];
        first_free_stream_ = reader.next_free;
        reader = StreamReader{};
        reader.phase = StreamReader::Phase::reserved;
    }
    return ticket;
}

std::expected<SourceStart, Prepare>
SourcePool::prepare(const SourceTicket& ticket, const SoundData& sound, bool loop) noexcept {
    SourceStart start;
    start.kind = sound.kind;
    switch (sound.kind) {
    case SourceKind::decoded:
        start.decoded = sound.decoded;
        return start;
    case SourceKind::ima:
        start.ima = &sound.ima;
        return start;
    case SourceKind::vorbis: {
        // The load checked the file with a decoder of the same size.
        const std::expected<codec::VorbisDecoder, codec::VorbisFailure> decoder =
            codec::VorbisDecoder::open(decoder_memory(ticket.decoder), sound.file);
        if (!decoder) {
            return std::unexpected(Prepare::failed);
        }
        start.decoder = *decoder;
        start.file = sound.file;
        return start;
    }
    case SourceKind::stream: {
        if (const std::expected<void, Prepare> prepared = prepare_stream(ticket, sound, loop);
            !prepared) {
            return std::unexpected(prepared.error());
        }
        start.stream = &memory_.streams[ticket.stream];
        return start;
    }
    }
    return std::unexpected(Prepare::failed);
}

std::expected<void, Prepare>
SourcePool::prepare_stream(const SourceTicket& ticket, const SoundData& sound, bool loop) noexcept {
    StreamReader& reader = memory_.readers[ticket.stream];
    if (reader.phase == StreamReader::Phase::reserved) {
        void* handle = nullptr;
        std::uint64_t size = 0;
        if (host_->open(sound.path, &handle, &size) != RKAU_OK) {
            return std::unexpected(Prepare::failed);
        }
        reader.phase = StreamReader::Phase::opening;
        reader.host_stream = handle;
        reader.path = sound.path;
        reader.file_size = size;
        reader.pass_end = size;
        reader.loop = loop;
        send_reads(*host_, memory_.streams[ticket.stream], reader);
    }
    if (reader.phase == StreamReader::Phase::playing) {
        // Ready at an earlier update, when the command queue was full.
        return {};
    }
    if (reader.phase != StreamReader::Phase::opening) {
        return std::unexpected(Prepare::failed);
    }
    if (!reader.header_read) {
        if (const std::expected<void, Prepare> header = read_header(ticket); !header) {
            return header;
        }
        // The loop range is known now, so a short file can read its next
        // pass.
        send_reads(*host_, memory_.streams[ticket.stream], reader);
    }
    if (!reader.markers_read) {
        if (const std::expected<void, Prepare> markers = read_markers(ticket); !markers) {
            return markers;
        }
    }
    const StreamSlot& slot = memory_.streams[ticket.stream];
    // The voice starts with all first blocks done, so that it does not wait
    // at its start.
    if (has_request(slot)) {
        return std::unexpected(Prepare::wait);
    }
    for (const StreamBlock& block : slot.blocks) {
        if (phase_of(block) == block_state::failed) {
            return std::unexpected(Prepare::failed);
        }
    }
    // Blocks with only header bytes are free for the next reads.
    for (std::uint32_t index = 0; index < slot.start_block; ++index) {
        slot.blocks[index].state.store(block_state::empty, std::memory_order_relaxed);
    }
    reader.phase = StreamReader::Phase::playing;
    send_reads(*host_, memory_.streams[ticket.stream], reader);
    return {};
}

std::expected<void, Prepare> SourcePool::read_header(const SourceTicket& ticket) noexcept {
    StreamSlot& slot = memory_.streams[ticket.stream];
    StreamReader& reader = memory_.readers[ticket.stream];
    const std::expected<std::size_t, Prepare> prefix = done_prefix(slot);
    if (!prefix) {
        return std::unexpected(prefix.error());
    }
    const std::string_view bytes(reinterpret_cast<const char*>(slot.ring.data()), *prefix);
    // More bytes can come when the file and the ring have room for them.
    const bool can_grow =
        *prefix < reader.file_size && *prefix < std::size_t{slot.block_size} * slot.blocks.size();
    constexpr std::size_t magic_size = 4;
    if (bytes.size() < magic_size) {
        return std::unexpected(can_grow ? Prepare::wait : Prepare::failed);
    }
    const std::expected<std::uint64_t, Prepare> header =
        codec::is_ogg(bytes)
            ? read_vorbis_header(bytes, decoder_memory(ticket.decoder), slot, reader)
            : read_wav_header(bytes, slot, reader);
    if (!header) {
        return std::unexpected(header.error() == Prepare::wait && !can_grow ? Prepare::failed
                                                                            : header.error());
    }
    // The voice starts at the end of the last header byte, so that a header
    // that fills its last block starts at the end of that block.
    slot.start_block = static_cast<std::uint32_t>((*header - 1) / slot.block_size);
    slot.start_offset = static_cast<std::uint32_t>(((*header - 1) % slot.block_size) + 1);
    reader.header_read = true;
    return {};
}

std::expected<void, Prepare> SourcePool::read_markers(const SourceTicket& ticket) noexcept {
    StreamSlot& slot = memory_.streams[ticket.stream];
    StreamReader& reader = memory_.readers[ticket.stream];
    if (slot.marker_memory.empty() || slot.format != StreamFormat::wav) {
        reader.markers_read = true;
        return {};
    }
    StreamBlock& tail = slot.tail;
    const std::uint64_t tail_phase = phase_of(tail);
    if (tail_phase == block_state::requested) {
        return std::unexpected(Prepare::wait);
    }
    if (tail_phase == block_state::empty && reader.tail_offset < reader.file_size) {
        // The chunks after the samples: at most one block of them.
        const auto size = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(slot.block_size, reader.file_size - reader.tail_offset));
        tail.file_offset = reader.tail_offset;
        tail.requested = size;
        tail.pass_end = false;
        tail.state.store(block_state::requested, std::memory_order_release);
        if (host_->read(reader.host_stream, reader.tail_offset, slot.marker_memory.data(), size,
                        request_of(tail)) != RKAU_OK) {
            // The host takes no read now: try again at the next update.
            tail.state.store(block_state::empty, std::memory_order_relaxed);
            return std::unexpected(Prepare::wait);
        }
        // A host can complete the read inside the call.
        if (phase_of(tail) == block_state::requested) {
            return std::unexpected(Prepare::wait);
        }
    }
    // The marker chunks before the samples, and the ones after them when
    // the read gave all bytes. A failed read only loses the markers.
    codec::WavMarkerChunks chunks;
    constexpr std::size_t riff_header_size = 12;
    const std::string_view header(reinterpret_cast<const char*>(slot.ring.data()),
                                  static_cast<std::size_t>(reader.header_size));
    if (header.size() > riff_header_size) {
        codec::find_wav_marker_chunks(header.substr(riff_header_size), chunks);
    }
    const std::uint64_t tail_state = tail.state.load(std::memory_order_acquire);
    if ((tail_state & block_state::phase_mask) == block_state::done &&
        (tail_state & block_state::size_mask) == tail.requested) {
        codec::find_wav_marker_chunks(
            std::string_view(reinterpret_cast<const char*>(slot.marker_memory.data()),
                             tail.requested),
            chunks);
    }
    // The markers go into the memory after the block of the read. Their
    // objects end here, and the arena keeps their memory.
    MarkerArena arena{.memory = slot.marker_memory.subspan(slot.block_size), .used = 0};
    const HostAllocator allocator(rkau_allocator{
        .user_data = &arena,
        .allocate = &MarkerArena::allocate,
        .deallocate = &MarkerArena::deallocate,
    });
    std::expected<codec::WavMarkers, Error> markers = codec::make_wav_markers(
        chunks, slot.frame_count, allocator, RKAU_MEMORY_TAG_STREAM, max_stream_markers_);
    std::expected<MarkerPoints, Error> points = std::unexpected(Error::out_of_memory);
    if (markers) {
        points = MarkerPoints::make(*markers, allocator);
        reader.marker_problems = markers->problems();
    }
    if (points) {
        slot.markers = points->points();
    } else {
        reader.markers_too_large = true;
    }
    reader.report_markers = true;
    reader.markers_read = true;
    return {};
}

void SourcePool::report_marker_problems(StreamWarning warn, void* user_data) noexcept {
    for (StreamReader& reader : memory_.readers) {
        if (!reader.report_markers) {
            continue;
        }
        reader.report_markers = false;
        const codec::WavMarkerProblems& problems = reader.marker_problems;
        const auto report = [&](bool problem, std::string_view message) noexcept {
            if (problem) {
                warn(user_data, reader.path, message);
            }
        };
        report(reader.markers_too_large,
               "the markers of the stream do not fit in its marker memory; it plays with no "
               "markers");
        report(problems.over_limit > 0,
               "the stream has more markers than max_stream_markers; the later ones are not used");
        report(problems.after_end > 0,
               "the stream has markers after its last frame; they are not used");
        report(problems.bad_names > 0,
               "the stream has marker names that are not UTF-8; the names are empty");
        report(problems.cut_regions > 0,
               "the stream has regions that go past its last frame; they end at the last frame");
    }
}

void SourcePool::release(const SourceTicket& ticket) noexcept {
    if (ticket.decoder != SourceTicket::none) {
        memory_.free_decoders[free_decoder_count_++] = ticket.decoder;
    }
    if (ticket.stream == SourceTicket::none) {
        return;
    }
    StreamReader& reader = memory_.readers[ticket.stream];
    reader.retired = Retired{};
    if (reader.phase == StreamReader::Phase::reserved) {
        reader.phase = StreamReader::Phase::free;
        reader.next_free = first_free_stream_;
        first_free_stream_ = ticket.stream;
        return;
    }
    if (!has_request(memory_.streams[ticket.stream])) {
        close(ticket.stream);
        return;
    }
    // The host can still read into the ring: the stream closes when the
    // last read is done.
    reader.phase = StreamReader::Phase::closing;
}

// NOLINTNEXTLINE(readability-make-member-function-const): it changes the pool memory.
void SourcePool::retire(const SourceTicket& ticket, std::uint32_t voice,
                        std::uint32_t start_number) noexcept {
    const Retired retired{.retired = true, .voice = voice, .start_number = start_number};
    if (ticket.decoder != SourceTicket::none) {
        memory_.retired_decoders[ticket.decoder] = retired;
    }
    if (ticket.stream != SourceTicket::none) {
        memory_.readers[ticket.stream].retired = retired;
    }
}

bool SourcePool::voice_is_done(const Retired& retired) const noexcept {
    const VoiceSlot& slot = voices_[retired.voice];
    if (slot.finished.load(std::memory_order_acquire) == retired.start_number) {
        return true;
    }
    // Start numbers count up and wrap at 2^32: a later start is ahead by
    // less than half of the range.
    constexpr std::uint32_t half_range = 0x80000000U;
    const std::uint32_t ahead = slot.applied.load(std::memory_order_acquire) - retired.start_number;
    return ahead != 0 && ahead < half_range;
}

void SourcePool::update() noexcept {
    for (std::size_t index = 0; index < memory_.retired_decoders.size(); ++index) {
        Retired& retired = memory_.retired_decoders[index];
        if (retired.retired && voice_is_done(retired)) {
            retired = Retired{};
            memory_.free_decoders[free_decoder_count_++] = static_cast<std::uint32_t>(index);
        }
    }
    for (std::size_t index = 0; index < memory_.readers.size(); ++index) {
        const Retired& retired = memory_.readers[index].retired;
        if (retired.retired && voice_is_done(retired)) {
            release(SourceTicket{
                .decoder = SourceTicket::none,
                .stream = static_cast<std::uint32_t>(index),
            });
        }
    }
    for (std::size_t index = 0; index < memory_.readers.size(); ++index) {
        StreamReader& reader = memory_.readers[index];
        const auto stream = static_cast<std::uint32_t>(index);
        if (reader.phase == StreamReader::Phase::opening ||
            reader.phase == StreamReader::Phase::playing) {
            send_reads(*host_, memory_.streams[index], reader);
        } else if (reader.phase == StreamReader::Phase::closing &&
                   !has_request(memory_.streams[index])) {
            close(stream);
        }
    }
}

void SourcePool::close(std::uint32_t stream) noexcept {
    StreamReader& reader = memory_.readers[stream];
    host_->close(reader.host_stream);
    StreamSlot& slot = memory_.streams[stream];
    for (StreamBlock& block : slot.blocks) {
        block.state.store(block_state::empty, std::memory_order_relaxed);
    }
    slot.tail.state.store(block_state::empty, std::memory_order_relaxed);
    slot.markers = {};
    reader = StreamReader{};
    reader.next_free = first_free_stream_;
    first_free_stream_ = stream;
}

bool SourcePool::has_pending_reads() const noexcept {
    return std::ranges::any_of(memory_.streams, has_request);
}

void SourcePool::close_all() noexcept {
    for (std::size_t index = 0; index < memory_.readers.size(); ++index) {
        const StreamReader::Phase phase = memory_.readers[index].phase;
        if (phase != StreamReader::Phase::free && phase != StreamReader::Phase::reserved) {
            close(static_cast<std::uint32_t>(index));
        }
    }
}

} // namespace rakit::audio
