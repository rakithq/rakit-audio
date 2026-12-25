#include "core/source_pool.hpp"

#include "codec/file_loop.hpp"
#include "codec/mp3_file.hpp"
#include "codec/riff.hpp"
#include "codec/vorbis.hpp"
#include "codec/wav.hpp"
#include "codec/wav_markers.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/loop_points.hpp"
#include "core/markers.hpp"
#include "core/music_settings.hpp"
#include "core/plugins.hpp"
#include "core/prepare.hpp"
#include "core/stream_calls.hpp"
#include "core/stream_ending.hpp"
#include "core/stream_ring.hpp"
#include "core/voice_source.hpp"
#include "core/vorbis_search.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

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
    if (format.code == codec::wav_format_ima_adpcm && format.block_align > slot.block_size) {
        // A block must fit in the ring next to the block before it.
        return std::unexpected(Prepare::failed);
    }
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

// Opens a stream of a decoder plug-in from the start of its file, and gives
// the offset of its encoded audio. The audio must start in `bytes`, the
// first blocks of the ring: the stream plays from there.
std::expected<std::uint64_t, Prepare> read_plugin_header(DecoderType& type, std::string_view bytes,
                                                         std::span<std::byte> memory,
                                                         StreamSlot& slot,
                                                         StreamReader& reader) noexcept {
    rkau_decoder_info info{};
    if (!type.open(bytes, reader.file_size, info) || type.slot_size() > memory.size() ||
        info.data_offset > bytes.size()) {
        return std::unexpected(Prepare::failed);
    }
    slot.format = StreamFormat::plugin;
    slot.plugin = &type;
    slot.plugin_info = info;
    slot.plugin_memory = memory;
    slot.frame_count = info.frame_count;
    slot.data_end = info.data_offset + info.data_size;
    slot.channel_count = info.channel_count;
    slot.sample_rate = info.sample_rate;
    reader.loop_start = info.data_offset;
    reader.loop_end = slot.data_end;
    return info.data_offset;
}

// Sends reads into the empty blocks of a stream, in ring order, until a
// block is not empty, the file has no more bytes, or the host takes no more
// reads.
void send_reads(StreamCalls& host, const StreamSlot& slot, StreamReader& reader) noexcept {
    while (!reader.on_hold) {
        StreamBlock& block = slot.blocks[reader.next_block];
        if (phase_of(block) != block_state::empty) {
            return;
        }
        if (reader.next_offset >= reader.pass_end) {
            // The next pass starts at the loop start, which is known when
            // the range of the play is ready.
            if (!reader.loop || reader.range_step != StreamReader::RangeStep::ready ||
                reader.loop_start >= reader.loop_end) {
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

// Lets the ring start again with the bytes from `byte` to before `end`. The
// host must use no block.
void restart_ring(StreamSlot& slot, StreamReader& reader, std::uint64_t byte,
                  std::uint64_t end) noexcept {
    for (StreamBlock& block : slot.blocks) {
        block.state.store(block_state::empty, std::memory_order_relaxed);
    }
    slot.start_block = 0;
    slot.start_offset = 0;
    reader.next_block = 0;
    reader.next_offset = byte;
    reader.pass_end = end;
    reader.on_hold = false;
}

// Sets the frames of a play with no loop. Gives Prepare::failed for a start
// after the end of the sound.
std::expected<void, Prepare> set_frames_once(const SoundLength& length,
                                             SourceStart& start) noexcept {
    start.loop = false;
    start.loop_start = 0;
    start.loop_end = 0;
    start.pass_end = length.frame_count;
    if (start.first_frame > 0 && length.frame_count > 0 &&
        start.first_frame >= length.frame_count) {
        return std::unexpected(Prepare::failed);
    }
    return {};
}

// Sets the frames of a layer of a section of music, whose passes all have the
// length of the section. Gives the problem with the length of the sound.
LoopProblem set_section_frames(const PlayRange& range, const SoundLength& length,
                               SourceStart& start) noexcept {
    start.frame_count = length.frame_count;
    start.loop = true;
    start.loop_start = 0;
    start.pass_end = section_frames(range.section_seconds, length.sample_rate);
    start.loop_end = length.frame_count == start.pass_end ? 0 : start.pass_end;
    start.pads = length.frame_count < start.pass_end;
    return start.pads && length.frame_count > 0 ? LoopProblem::shorter_than_section
                                                : LoopProblem::none;
}

// Sets the frames that a play of `range` plays of a sound of `length`.
// `points` are the loop points of its file, and a loop has at least
// `min_frames`. Gives the problem with the loop points, or Prepare::failed for
// a start after the end.
std::expected<LoopProblem, Prepare> set_frames(const PlayRange& range, const LoopPoints& points,
                                               const SoundLength& length, std::uint64_t min_frames,
                                               SourceStart& start) noexcept {
    if (range.is_section()) {
        return set_section_frames(range, length, start);
    }
    start.first_frame = frame_at(range.start_seconds, length.sample_rate);
    start.frame_count = length.frame_count;
    const auto once = [&](LoopProblem problem) noexcept {
        return set_frames_once(length, start).transform([problem] noexcept { return problem; });
    };
    if (!range.loop) {
        return once(LoopProblem::none);
    }
    const ResolvedLoop loop =
        resolve_loop(range.points.value_or(points), length.frame_count, min_frames);
    start.loop = true;
    start.loop_start = loop.start;
    start.loop_end = loop.end < length.frame_count || length.frame_count == 0 ? loop.end : 0;
    start.pass_end = loop.end;
    if (start.loop_end > 0 && start.first_frame >= loop.end) {
        // It starts in the ending, which plays once.
        return once(loop.problem);
    }
    if (loop.end > 0 && start.first_frame >= loop.end) {
        // The place where the loop is after this time.
        start.first_frame =
            loop.start + ((start.first_frame - loop.start) % (loop.end - loop.start));
    }
    return loop.problem;
}

// True when the sound is known to end before its loop does.
bool ends_in_loop(const SourceStart& start) noexcept {
    return start.pads && start.frame_count > 0;
}

// The places of the decoder states in the memory of a stream. The search uses
// the last two.
constexpr std::size_t ending_state_index = 0;
constexpr std::size_t loop_state_index = 1;
constexpr std::size_t search_state_index = 2;

// Marks the calls of the decoder plug-in of a stream, if it has one, on the
// game thread.
class PluginCall {
  public:
    explicit PluginCall(const StreamSlot& slot) noexcept {
        if (slot.format == StreamFormat::plugin) {
            call_.emplace(*slot.plugin);
        }
    }

  private:
    std::optional<DecoderType::GameCall> call_;
};

// Where a stream with no Vorbis decoder finds a frame: the byte in the file,
// and the frames to drop from there.
struct FramePlace {
    std::uint64_t byte = 0;
    std::uint64_t skip = 0;
};
FramePlace place_of(const StreamSlot& slot, std::uint64_t data_offset,
                    std::uint64_t frame) noexcept {
    if (slot.format == StreamFormat::plugin) {
        const DecoderType::GameCall call(*slot.plugin);
        FramePlace place;
        slot.plugin->seek(slot.plugin_memory.data(), slot.plugin_info, frame, place.byte,
                          place.skip);
        place.byte = data_offset + std::min(place.byte, slot.data_end - data_offset);
        return place;
    }
    // A PCM block has one frame.
    const std::uint32_t block_frames =
        slot.wav.code == codec::wav_format_ima_adpcm ? slot.wav.block_frames : 1;
    return {
        .byte =
            std::min(data_offset + (frame / block_frames * slot.wav.block_align), slot.data_end),
        .skip = frame % block_frames,
    };
}

// Lets the ring start again with the ending, when the voice left its loop and
// the host uses no block.
void refill_ending(StreamSlot& slot, StreamReader& reader) noexcept {
    if (slot.ring_use.load(std::memory_order_acquire) != RingUse::left) {
        return;
    }
    reader.on_hold = true;
    if (!slot.ending_goes_on || has_request(slot)) {
        return;
    }
    reader.loop = false;
    restart_ring(slot, reader, reader.ending_byte, slot.data_end);
    slot.ring_use.store(RingUse::ending, std::memory_order_release);
}

} // namespace

SourcePool::SourcePool(const SourceMemory& memory, StreamCalls& streams,
                       std::uint32_t max_stream_markers, const PluginRegistry& plugins) noexcept
    : memory_(memory), host_(&streams), plugins_(&plugins),
      max_stream_markers_(max_stream_markers) {
    // Free lists that give the lowest index first.
    for (std::size_t index = memory_.free_decoders.size(); index-- > 0;) {
        memory_.free_decoders[free_decoder_count_++] = static_cast<std::uint32_t>(index);
    }
    for (std::size_t index = memory_.readers.size(); index-- > 0;) {
        memory_.readers[index].next_free = first_free_stream_;
        first_free_stream_ = static_cast<std::uint32_t>(index);
        ++free_stream_count_;
    }
}

bool SourcePool::reserve_decoder(SourceTicket& ticket) noexcept {
    if (ticket.decoder == SourceTicket::none && free_decoder_count_ > 0) {
        ticket.decoder = memory_.free_decoders[--free_decoder_count_];
    }
    return ticket.decoder != SourceTicket::none;
}

void SourcePool::release_decoder(SourceTicket& ticket) noexcept {
    if (ticket.decoder != SourceTicket::none) {
        memory_.free_decoders[free_decoder_count_++] = ticket.decoder;
        ticket.decoder = SourceTicket::none;
    }
}

std::expected<SourceTicket, Error> SourcePool::reserve(const SoundData& sound) noexcept {
    SourceTicket ticket;
    if (sound.kind == SourceKind::stream && !has_free_stream()) {
        return std::unexpected(Error::pool_full);
    }
    if (sound.kind == SourceKind::stream) {
        ticket.stream = first_free_stream_;
        StreamReader& reader = memory_.readers[ticket.stream];
        first_free_stream_ = reader.next_free;
        --free_stream_count_;
        reader = StreamReader{};
        reader.phase = StreamReader::Phase::reserved;
    }
    return ticket;
}

std::expected<SourceStart, Prepare> SourcePool::prepare(const SourceTicket& ticket,
                                                        const SoundData& sound,
                                                        const PlayRange& range) noexcept {
    SourceStart start;
    start.kind = sound.kind;
    start.loop = range.loop;
    const SoundLength length = sound.kind != SourceKind::stream ? length_of(sound) : SoundLength();
    // A sound in memory with no frames ends at once: it has no place for a
    // start or a loop. The length of a stream comes from its file.
    if (length.frame_count > 0) {
        if (const std::expected<LoopProblem, Prepare> set =
                set_frames(range, sound.loop, length,
                           min_loop_frames_of(sound.kind, length.sample_rate), start);
            !set) {
            return std::unexpected(set.error());
        }
    }
    switch (sound.kind) {
    case SourceKind::decoded:
        start.decoded = sound.decoded;
        return start;
    case SourceKind::ima:
        start.ima = &sound.ima;
        return start;
    case SourceKind::vorbis:
    case SourceKind::plugin:
    case SourceKind::mp3:
        start.mp3 = sound.mp3;
        start.vorbis = sound.vorbis;
        start.plugin = sound.plugin;
        if (ticket.decoder != SourceTicket::none) {
            start.reader_memory = memory_.decoders.subspan(
                std::size_t{ticket.decoder} * memory_.decoder_stride, memory_.decoder_stride);
        }
        return start;
    case SourceKind::stream: {
        if (const std::expected<void, Prepare> prepared = prepare_stream(ticket, sound, range);
            !prepared) {
            return std::unexpected(prepared.error());
        }
        start = memory_.readers[ticket.stream].start;
        start.kind = SourceKind::stream;
        start.stream = &memory_.streams[ticket.stream];
        return start;
    }
    }
    return std::unexpected(Prepare::failed);
}

std::expected<void, Prepare> SourcePool::prepare_stream(const SourceTicket& ticket,
                                                        const SoundData& sound,
                                                        const PlayRange& range) noexcept {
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
        reader.loop = range.loop;
        reader.start.loop = range.loop;
        StreamSlot& opened = memory_.streams[ticket.stream];
        opened.start_skip = 0;
        opened.loop_skip = 0;
        opened.loop_state = {};
        opened.ending = nullptr;
        opened.ending_goes_on = false;
        opened.ending_frame = 0;
        opened.ending_state = {};
        opened.ring_use.store(RingUse::loop, std::memory_order_relaxed);
        reader.ending = rakit::audio::find_ending(sound.endings, range.loop_key());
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
    }
    if (!reader.markers_read) {
        if (const std::expected<void, Prepare> chunks = read_chunks(ticket, range); !chunks) {
            return chunks;
        }
    }
    if (reader.finds_loop) {
        const std::expected<void, Prepare> found =
            find_loop_chunk(memory_.streams[ticket.stream], reader);
        if (!found && found.error() == Prepare::wait) {
            return found;
        }
        // A failed read only loses the loop points.
        reader.finds_loop = false;
    }
    if (const std::expected<void, Prepare> prepared = prepare_range(ticket, range); !prepared) {
        return prepared;
    }
    const StreamSlot& slot = memory_.streams[ticket.stream];
    // A short file can read its next pass now.
    send_reads(*host_, slot, reader);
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

std::expected<void, Prepare> SourcePool::read_header(const SourceTicket& ticket) const noexcept {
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
    const std::span<std::byte> slot_memory = decoder_memory_of(ticket.stream);
    const std::span<std::byte> decoder_memory =
        slot_memory.first(slot_memory.size() - stream_state_memory_size());
    if (plugins_->may_decode(reader.path)) {
        // A decoder plug-in gets the bytes of the whole ring, or the whole
        // file.
        if (can_grow) {
            return std::unexpected(Prepare::wait);
        }
        if (DecoderType* type = plugins_->find_decoder(reader.path, bytes); type != nullptr) {
            const std::expected<std::uint64_t, Prepare> header =
                read_plugin_header(*type, bytes, decoder_memory, slot, reader);
            if (!header) {
                return std::unexpected(header.error());
            }
            slot.start_block = static_cast<std::uint32_t>(*header / slot.block_size);
            slot.start_offset = static_cast<std::uint32_t>(*header % slot.block_size);
            if (slot.start_block > 0 && slot.start_offset == 0) {
                // The audio starts at the end of the block before, as for
                // the built-in formats.
                --slot.start_block;
                slot.start_offset = slot.block_size;
            }
            reader.header_read = true;
            return {};
        }
    }
    constexpr std::size_t magic_size = 4;
    if (bytes.size() < magic_size) {
        return std::unexpected(can_grow ? Prepare::wait : Prepare::failed);
    }
    if (codec::starts_as_mp3(bytes)) {
        reader.is_mp3 = true;
        return std::unexpected(Prepare::failed);
    }
    const std::expected<std::uint64_t, Prepare> header =
        codec::is_vorbis_file(bytes) ? read_vorbis_header(bytes, decoder_memory, slot, reader)
                                     : read_wav_header(bytes, slot, reader);
    if (!header) {
        return std::unexpected(header.error() == Prepare::wait && !can_grow ? Prepare::failed
                                                                            : header.error());
    }
    // The voice starts at the end of the last header byte, so that a header
    // that fills its last block starts at the end of that block.
    slot.start_block = static_cast<std::uint32_t>((*header - 1) / slot.block_size);
    slot.start_offset = static_cast<std::uint32_t>(((*header - 1) % slot.block_size) + 1);
    if (slot.format == StreamFormat::vorbis) {
        reader.file_loop = codec::read_vorbis_loop(bytes);
    }
    reader.header_read = true;
    return {};
}

std::expected<void, Prepare> SourcePool::read_chunks(const SourceTicket& ticket,
                                                     const PlayRange& range) noexcept {
    StreamSlot& slot = memory_.streams[ticket.stream];
    StreamReader& reader = memory_.readers[ticket.stream];
    // The markers and the loop points of a music file have no meaning.
    const bool wants_markers = !slot.marker_memory.empty() && !range.is_section();
    const bool wants_loop = range.loop && !range.points && !range.is_section();
    if (slot.format != StreamFormat::wav || (!wants_markers && !wants_loop)) {
        reader.markers_read = true;
        return {};
    }
    // With no marker memory, the mirror of the ring takes the read: the voice
    // does not use it yet.
    const std::span<std::byte> tail_memory =
        wants_markers ? slot.marker_memory.first(slot.block_size) : slot.ring.last(slot.block_size);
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
        if (host_->read(reader.host_stream, reader.tail_offset, tail_memory.data(), size,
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
    // The chunks before the samples, and the ones after them when the read
    // gave all bytes. A failed read only loses the markers and the loop.
    codec::WavMarkerChunks chunks;
    codec::find_wav_file_marker_chunks(
        std::string_view(reinterpret_cast<const char*>(slot.ring.data()),
                         static_cast<std::size_t>(reader.header_size)),
        chunks);
    const std::uint64_t tail_state = tail.state.load(std::memory_order_acquire);
    if ((tail_state & block_state::phase_mask) == block_state::done &&
        (tail_state & block_state::size_mask) == tail.requested) {
        codec::find_wav_marker_chunks(
            std::string_view(reinterpret_cast<const char*>(tail_memory.data()), tail.requested),
            chunks, reader.file_size - reader.tail_offset - tail.requested);
    }
    tail.state.store(block_state::empty, std::memory_order_relaxed);
    reader.file_loop = codec::read_smpl_loop(chunks.loops);
    reader.finds_loop =
        wants_loop && chunks.loops.empty() &&
        reader.file_size - std::min(reader.tail_offset, reader.file_size) > slot.block_size;
    if (wants_markers) {
        make_markers(chunks, slot, reader);
    }
    reader.markers_read = true;
    return {};
}

std::expected<void, Prepare> SourcePool::hold_ring(StreamSlot& slot,
                                                   StreamReader& reader) const noexcept {
    reader.on_hold = true;
    if (reader.search_file.host == nullptr) {
        if (has_request(slot)) {
            return std::unexpected(Prepare::wait);
        }
        reader.search_file = StreamFile{
            .host = host_,
            .stream = reader.host_stream,
            .slot = &slot,
            .size = reader.file_size,
        };
    }
    return {};
}

std::expected<void, Prepare> SourcePool::find_loop_chunk(StreamSlot& slot,
                                                         StreamReader& reader) const noexcept {
    if (const std::expected<void, Prepare> held = hold_ring(slot, reader); !held) {
        return held;
    }
    // From chunk header to chunk header, so that a large chunk costs one read.
    // The limit is for broken files: each chunk can cost a read.
    constexpr std::uint32_t max_chunks = 64;
    for (; reader.chunks_seen < max_chunks; ++reader.chunks_seen) {
        const std::expected<std::string_view, Prepare> header = reader.chunk_window.get(
            reader.search_file, reader.tail_offset, codec::chunk_header_size);
        if (!header) {
            return std::unexpected(header.error());
        }
        if (header->size() < codec::chunk_header_size) {
            return {};
        }
        const std::uint32_t size = codec::read_u32(*header, sizeof(std::uint32_t));
        if (header->starts_with("smpl")) {
            const std::size_t wanted = std::min<std::size_t>(
                codec::chunk_header_size + std::size_t{size}, slot.block_size);
            const std::expected<std::string_view, Prepare> chunk =
                reader.chunk_window.get(reader.search_file, reader.tail_offset, wanted);
            if (!chunk) {
                return std::unexpected(chunk.error());
            }
            reader.file_loop = codec::read_smpl_loop(
                chunk->substr(codec::chunk_header_size, wanted - codec::chunk_header_size));
            return {};
        }
        // An odd size has a padding byte.
        reader.tail_offset += codec::chunk_header_size + std::uint64_t{size} + (size % 2);
        if (reader.tail_offset >= reader.file_size) {
            return {};
        }
    }
    return {};
}

void SourcePool::make_markers(const codec::WavMarkerChunks& chunks, StreamSlot& slot,
                              StreamReader& reader) const noexcept {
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
}

std::expected<void, Prepare> SourcePool::prepare_range(const SourceTicket& ticket,
                                                       const PlayRange& range) noexcept {
    using RangeStep = StreamReader::RangeStep;
    StreamSlot& slot = memory_.streams[ticket.stream];
    StreamReader& reader = memory_.readers[ticket.stream];
    if (reader.range_step == RangeStep::frames) {
        if (const std::expected<void, Prepare> found = find_frames(ticket, range); !found) {
            return found;
        }
    }
    if (reader.range_step == RangeStep::ready) {
        return {};
    }
    const bool vorbis = slot.format == StreamFormat::vorbis;
    if (reader.range_step < RangeStep::ending) {
        if (const std::expected<void, Prepare> found =
                vorbis ? find_vorbis_loop(ticket) : find_loop(slot, reader);
            !found) {
            return found;
        }
        const SourceStart& start = reader.start;
        const bool can_have_ending = start.loop && start.loop_end > 0 &&
                                     start.loop_end != start.frame_count && !ends_in_loop(start);
        reader.range_step = can_have_ending ? RangeStep::ending : RangeStep::start;
    }
    if (reader.range_step < RangeStep::start) {
        if (const std::expected<void, Prepare> prepared = prepare_ending(ticket); !prepared) {
            return prepared;
        }
        reader.range_step = RangeStep::start;
    }
    if (reader.range_step == RangeStep::start) {
        if (!vorbis) {
            find_start(slot, reader);
        } else if (const std::expected<void, Prepare> found = find_vorbis_start(ticket); !found) {
            return found;
        }
        reader.range_step = RangeStep::refill;
    }
    const std::uint64_t first_end = reader.loop ? reader.loop_end : slot.data_end;
    if (!reader.on_hold && reader.start.first_frame == 0 &&
        reader.start_byte == reader.data_offset && reader.pass_end == reader.file_size &&
        reader.next_offset < first_end) {
        // The ring has the start of the sound, and no byte after the loop.
        reader.pass_end = first_end;
        reader.range_step = RangeStep::ready;
        return {};
    }
    // Start the ring again at the first frame, when the host uses no block.
    reader.on_hold = true;
    if (has_request(slot)) {
        return std::unexpected(Prepare::wait);
    }
    if (reader.start_byte >= first_end) {
        return std::unexpected(Prepare::failed);
    }
    reader.range_step = RangeStep::ready;
    restart_ring(slot, reader, reader.start_byte, first_end);
    send_reads(*host_, slot, reader);
    return {};
}

std::expected<void, Prepare> SourcePool::find_frames(const SourceTicket& ticket,
                                                     const PlayRange& range) noexcept {
    using RangeStep = StreamReader::RangeStep;
    StreamSlot& slot = memory_.streams[ticket.stream];
    StreamReader& reader = memory_.readers[ticket.stream];
    SoundLength length{.sample_rate = slot.sample_rate, .frame_count = slot.frame_count};
    if (slot.format == StreamFormat::vorbis) {
        const LoopPoints points = range.points.value_or(reader.file_loop);
        const bool part = range.loop && (points.start > 0 || points.end > 0 || range.is_section());
        if (range.start_seconds <= 0.0 && !part) {
            // The whole file: the voice finds its length at its end.
            reader.range_step = RangeStep::ready;
            return {};
        }
        // The search uses the ring, when the host uses no block.
        const bool begins = reader.search_file.host == nullptr;
        if (const std::expected<void, Prepare> held = hold_ring(slot, reader); !held) {
            return held;
        }
        if (begins) {
            const std::expected<std::size_t, Prepare> prefix = done_prefix(slot);
            if (!prefix) {
                return std::unexpected(prefix.error());
            }
            const std::size_t state_size = codec::VorbisDecoder::state_size();
            reader.search.start(slot.decoder, decoder_memory_of(ticket.stream).last(2 * state_size),
                                *prefix);
        }
        const std::expected<std::uint64_t, Prepare> frames =
            reader.search.length(reader.search_file);
        if (!frames) {
            return std::unexpected(frames.error());
        }
        length.frame_count = *frames;
        slot.data_end = reader.search.data_end();
    }
    const std::expected<LoopProblem, Prepare> problem =
        set_frames(range, reader.file_loop, length,
                   min_loop_frames(min_stream_loop_seconds, length.sample_rate), reader.start);
    if (!problem) {
        return std::unexpected(problem.error());
    }
    reader.loop_problem = *problem;
    reader.loop = reader.start.loop;
    if (slot.format == StreamFormat::vorbis && reader.loop && reader.start.loop_end == 0 &&
        reader.search.cut()) {
        // The voice must not play the frames after the length.
        reader.start.loop_end = reader.start.pass_end;
    }
    const SourceStart& start = reader.start;
    // A decoder plug-in can have its frame 0 after the start of its data.
    const std::uint64_t first_byte = slot.format == StreamFormat::plugin
                                         ? place_of(slot, reader.loop_start, 0).byte
                                         : reader.loop_start;
    const bool whole = start.first_frame == 0 && start.loop_start == 0 && start.loop_end == 0 &&
                       first_byte == reader.loop_start;
    reader.range_step = whole && !reader.on_hold ? RangeStep::ready : RangeStep::loop_start;
    return {};
}

std::span<std::byte> SourcePool::state_of(std::uint32_t stream, std::size_t index) const noexcept {
    const std::size_t state_size = codec::VorbisDecoder::state_size();
    return decoder_memory_of(stream)
        .last(stream_state_memory_size())
        .subspan(index * state_size, state_size);
}

std::expected<void, Prepare> SourcePool::find_vorbis_loop(const SourceTicket& ticket) noexcept {
    using RangeStep = StreamReader::RangeStep;
    StreamSlot& slot = memory_.streams[ticket.stream];
    StreamReader& reader = memory_.readers[ticket.stream];
    const SourceStart& start = reader.start;
    const std::span<std::byte> loop_state = state_of(ticket.stream, loop_state_index);
    if (reader.range_step == RangeStep::loop_start) {
        if (start.loop_start > 0) {
            const std::expected<VorbisPlace, Prepare> place =
                reader.search.find(reader.search_file, start.loop_start, loop_state);
            if (!place) {
                return std::unexpected(place.error());
            }
            reader.loop_start = place->offset;
            slot.loop_skip = place->skip;
            slot.loop_state = loop_state;
        }
        reader.range_step = RangeStep::loop_end;
    }
    if (reader.range_step == RangeStep::loop_end && start.loop_end > 0 && !ends_in_loop(start)) {
        // The pass ends after the packet of its last frame.
        const std::expected<VorbisPlace, Prepare> last =
            reader.search.find(reader.search_file, start.loop_end - 1, {});
        if (!last) {
            return std::unexpected(last.error());
        }
        reader.loop_end = last->end;
    }
    return {};
}

std::expected<void, Prepare> SourcePool::find_vorbis_start(const SourceTicket& ticket) noexcept {
    StreamSlot& slot = memory_.streams[ticket.stream];
    StreamReader& reader = memory_.readers[ticket.stream];
    reader.start_byte = slot.decoder.header_size();
    slot.start_skip = 0;
    if (reader.start.first_frame == 0) {
        slot.decoder.restart();
        return {};
    }
    // The state of the start goes into the decoder.
    const std::span<std::byte> state = state_of(ticket.stream, search_state_index);
    const std::expected<VorbisPlace, Prepare> place =
        reader.search.find(reader.search_file, reader.start.first_frame - 1, state);
    if (!place) {
        return std::unexpected(place.error());
    }
    reader.start_byte = place->offset;
    slot.start_skip = place->skip;
    slot.decoder.restore(state);
    return {};
}

std::expected<void, Prepare> SourcePool::prepare_ending(const SourceTicket& ticket) noexcept {
    using RangeStep = StreamReader::RangeStep;
    StreamSlot& slot = memory_.streams[ticket.stream];
    StreamReader& reader = memory_.readers[ticket.stream];
    if (reader.range_step != RangeStep::ending_kept) {
        const std::expected<void, Prepare> read = read_ending(ticket);
        if (!read && read.error() == Prepare::wait) {
            return read;
        }
        if (reader.ending != nullptr && reader.ending->filler == &reader) {
            reader.ending->filler = nullptr;
        }
        if (!read) {
            // The host cannot read the ending, or it is broken: this play has
            // none.
            reader.ending = nullptr;
            slot.ending_goes_on = false;
        }
        if (reader.range_step != RangeStep::ending) {
            reader.range_step = RangeStep::ending_kept;
        }
    }
    if (reader.range_step == RangeStep::ending_kept) {
        // The next search and the start use the ring, which has the ending.
        reader.on_hold = true;
        if (has_request(slot)) {
            return std::unexpected(Prepare::wait);
        }
        reader.search.forget_ring();
    }
    slot.ending = reader.ending;
    return {};
}

std::expected<void, Prepare> SourcePool::read_ending(const SourceTicket& ticket) noexcept {
    using RangeStep = StreamReader::RangeStep;
    StreamReader& reader = memory_.readers[ticket.stream];
    if (reader.range_step == RangeStep::ending) {
        if (const std::expected<void, Prepare> found = find_ending(ticket); !found) {
            return found;
        }
        if (reader.ending == nullptr || reader.ending->ready) {
            return {};
        }
        reader.range_step = RangeStep::ending_start;
    }
    if (reader.range_step == RangeStep::ending_start) {
        if (const std::expected<void, Prepare> started = start_keep(ticket); !started) {
            return started;
        }
        reader.range_step = RangeStep::keep_ending;
    }
    return keep_ending(ticket);
}

std::expected<void, Prepare> SourcePool::find_ending(const SourceTicket& ticket) noexcept {
    StreamSlot& slot = memory_.streams[ticket.stream];
    StreamReader& reader = memory_.readers[ticket.stream];
    const std::uint64_t first_frame = reader.start.loop_end;
    // The frames of the ending, or 0 when they are not known.
    const std::uint64_t frame_count =
        reader.start.frame_count > 0 ? reader.start.frame_count - first_frame : 0;
    const StreamEnding* ending = reader.ending;
    if (ending != nullptr && ending->filler != nullptr && ending->filler != &reader) {
        // Another play gets the frames.
        return std::unexpected(Prepare::wait);
    }
    if (ending != nullptr && ending->ready &&
        (ending->first_frame != first_frame || ending->channel_count != slot.channel_count ||
         ending->sample_rate != slot.sample_rate || ending->file_size != reader.file_size)) {
        // The frames are from another file: this play reads its ending late.
        reader.ending = nullptr;
        ending = nullptr;
    }
    std::uint64_t kept = 0;
    if (ending != nullptr && ending->ready) {
        kept = ending->frames;
    } else if (ending != nullptr) {
        kept = ending->samples.size() / slot.channel_count;
        kept = frame_count > 0 ? std::min(kept, frame_count) : kept;
        reader.ending->filler = &reader;
        reader.ending->first_frame = first_frame;
        reader.ending->frames = static_cast<std::uint32_t>(kept);
    }
    slot.ending_frame = first_frame + kept;
    slot.ending_goes_on = ending != nullptr && ending->ready
                              ? !ending->whole
                              : frame_count == 0 || kept < frame_count;
    if (!slot.ending_goes_on) {
        return {};
    }
    if (slot.format == StreamFormat::vorbis) {
        const std::span<std::byte> state = state_of(ticket.stream, ending_state_index);
        const std::expected<VorbisPlace, Prepare> place =
            reader.search.find(reader.search_file, slot.ending_frame, state);
        if (!place) {
            return std::unexpected(place.error());
        }
        reader.ending_byte = place->offset;
        slot.ending_skip = place->skip;
        slot.ending_state = state;
    } else {
        const FramePlace place = place_of(slot, reader.data_offset, slot.ending_frame);
        reader.ending_byte = place.byte;
        slot.ending_skip = place.skip;
    }
    slot.ending_goes_on = reader.ending_byte < slot.data_end;
    return {};
}

std::expected<void, Prepare> SourcePool::start_keep(const SourceTicket& ticket) noexcept {
    StreamSlot& slot = memory_.streams[ticket.stream];
    StreamReader& reader = memory_.readers[ticket.stream];
    reader.on_hold = true;
    if (has_request(slot)) {
        return std::unexpected(Prepare::wait);
    }
    // As a play that starts at the ending.
    const std::uint64_t first_frame = reader.ending->first_frame;
    std::uint64_t byte = 0;
    if (slot.format == StreamFormat::vorbis) {
        const std::span<std::byte> state = state_of(ticket.stream, search_state_index);
        const std::expected<VorbisPlace, Prepare> place =
            reader.search.find(reader.search_file, first_frame - 1, state);
        if (!place) {
            return std::unexpected(place.error());
        }
        byte = place->offset;
        slot.start_skip = place->skip;
        slot.decoder.restore(state);
    } else {
        const FramePlace place = place_of(slot, reader.data_offset, first_frame - 1);
        byte = place.byte;
        slot.start_skip = place.skip;
    }
    reader.filled = 0;
    if (byte >= slot.data_end) {
        // The file is shorter than it tells: it has no ending.
        reader.filler = VoiceSource();
        reader.ending->frames = 0;
        slot.ending_goes_on = false;
        return {};
    }
    restart_ring(slot, reader, byte, slot.data_end);
    SourceStart start = reader.start;
    start.kind = SourceKind::stream;
    start.stream = &slot;
    start.loop_start = 0;
    start.loop_end = 0;
    start.pass_end = start.frame_count;
    const PluginCall call(slot);
    reader.filler.start(start, false, first_frame, false);
    return {};
}

std::expected<void, Prepare> SourcePool::keep_ending(const SourceTicket& ticket) noexcept {
    StreamSlot& slot = memory_.streams[ticket.stream];
    StreamReader& reader = memory_.readers[ticket.stream];
    StreamEnding& ending = *reader.ending;
    SourceBuffer buffer;
    bool ended = false;
    bool sent = false;
    while (reader.filled < ending.frames && !ended) {
        const std::uint32_t wanted =
            std::min(ending.frames - reader.filled, SourceBuffer::max_advance);
        std::uint32_t count = 0;
        {
            const PluginCall call(slot);
            const SourceRead read = reader.filler.read(buffer, wanted);
            count = std::min(read.frames, wanted);
            ended = read.ended && count == read.frames;
            reader.filler.advance(buffer, count);
        }
        float* kept =
            ending.samples.subspan(std::size_t{reader.filled} * slot.channel_count).data();
        for (std::uint32_t frame = 0; frame < count; ++frame) {
            kept[0] = std::span(buffer.left)[frame + 1];
            kept[slot.channel_count - 1] = std::span(buffer.right)[frame + 1];
            kept += slot.channel_count;
        }
        reader.filled += count;
        if (count > 0) {
            sent = false;
        } else if (!ended) {
            // A host can complete the reads inside the call.
            if (sent) {
                return std::unexpected(Prepare::wait);
            }
            send_reads(*host_, slot, reader);
            sent = true;
        }
    }
    if (reader.filler.failed()) {
        return std::unexpected(Prepare::failed);
    }
    if (reader.filled < ending.frames) {
        // Only the decoder knew the length of the sound.
        ending.frames = reader.filled;
        slot.ending_goes_on = false;
    }
    ending.whole = !slot.ending_goes_on;
    ending.channel_count = slot.channel_count;
    ending.sample_rate = slot.sample_rate;
    ending.file_size = reader.file_size;
    ending.ready = true;
    return {};
}

std::expected<void, Prepare> SourcePool::find_loop(StreamSlot& slot,
                                                   StreamReader& reader) noexcept {
    const SourceStart& start = reader.start;
    const std::uint64_t data_offset = reader.loop_start;
    reader.data_offset = data_offset;
    const FramePlace loop = place_of(slot, data_offset, start.loop_start);
    reader.loop_start = loop.byte;
    slot.loop_skip = loop.skip;
    if (start.loop_end > 0 && !ends_in_loop(start)) {
        // The end of the block with the last frame. A decoder plug-in can need
        // some bytes after the ones of the frame.
        const bool plugin = slot.format == StreamFormat::plugin;
        const FramePlace place =
            place_of(slot, data_offset, plugin ? start.loop_end : start.loop_end - 1);
        const std::uint64_t end =
            place.byte + (plugin ? slot.block_size : std::uint32_t{slot.wav.block_align});
        reader.loop_end = std::min(end, slot.data_end);
    }
    if (reader.loop && reader.loop_start >= reader.loop_end) {
        return std::unexpected(Prepare::failed);
    }
    return {};
}

void SourcePool::find_start(StreamSlot& slot, StreamReader& reader) noexcept {
    SourceStart& start = reader.start;
    // The voice reads one frame more when it starts in the middle.
    const auto first_place = [&] noexcept {
        return place_of(slot, reader.data_offset,
                        start.first_frame - std::min<std::uint64_t>(start.first_frame, 1));
    };
    FramePlace first = first_place();
    if (reader.loop && first.byte >= reader.loop_end) {
        // Only a decoder plug-in with no frame count gives this: the start is
        // after an end that nothing tells before.
        start.first_frame = start.loop_start;
        first = first_place();
    }
    reader.start_byte = first.byte;
    slot.start_skip = first.skip;
}

void SourcePool::report_stream_problems(StreamWarning warn, void* user_data) noexcept {
    for (StreamReader& reader : memory_.readers) {
        if (reader.loop_problem != LoopProblem::none) {
            const std::string_view text =
                loop_problem_text(std::exchange(reader.loop_problem, LoopProblem::none));
            MessageBuilder message;
            message.append("the stream has ").append(text);
            warn(user_data, reader.path, message.view());
        }
        if (std::exchange(reader.other_layer_rate, false)) {
            MessageBuilder message;
            message.append("the stream has ").append(other_layer_rate_text);
            warn(user_data, reader.path, message.view());
        }
        if (std::exchange(reader.is_mp3, false)) {
            warn(user_data, reader.path,
                 "an MP3 file cannot play as a stream; use the load mode 'compressed' or "
                 "'decoded'");
        }
        if (!reader.report_markers) {
            continue;
        }
        reader.report_markers = false;
        if (reader.markers_too_large) {
            warn(user_data, reader.path,
                 "the markers of the stream do not fit in its marker memory; it plays with no "
                 "markers");
        }
        codec::for_each_marker_problem(reader.marker_problems, [&](std::string_view text) noexcept {
            MessageBuilder message;
            message.append("the stream has ").append(text);
            warn(user_data, reader.path, message.view());
        });
    }
}

void SourcePool::release(SourceTicket& ticket) noexcept {
    release_decoder(ticket);
    if (ticket.stream == SourceTicket::none) {
        return;
    }
    StreamReader& reader = memory_.readers[ticket.stream];
    if (reader.ending != nullptr && reader.ending->filler == &reader) {
        // The next play gets the frames.
        reader.ending->filler = nullptr;
    }
    reader.ending = nullptr;
    if (reader.phase == StreamReader::Phase::reserved) {
        reader.phase = StreamReader::Phase::free;
        reader.next_free = first_free_stream_;
        first_free_stream_ = ticket.stream;
        ++free_stream_count_;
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

void SourcePool::update() noexcept {
    for (std::size_t index = 0; index < memory_.readers.size(); ++index) {
        StreamReader& reader = memory_.readers[index];
        const auto stream = static_cast<std::uint32_t>(index);
        if (reader.phase == StreamReader::Phase::opening ||
            reader.phase == StreamReader::Phase::playing) {
            refill_ending(memory_.streams[index], reader);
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
    StreamReader closed;
    closed.is_mp3 = reader.is_mp3;
    closed.path = reader.is_mp3 ? reader.path : std::string_view();
    closed.next_free = first_free_stream_;
    reader = closed;
    first_free_stream_ = stream;
    ++free_stream_count_;
}

std::uint32_t SourcePool::closing_streams() const noexcept {
    return static_cast<std::uint32_t>(
        std::ranges::count(memory_.readers, StreamReader::Phase::closing, &StreamReader::phase));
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
