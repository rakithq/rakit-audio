#include "core/voice_source.hpp"

#include "codec/vorbis.hpp"
#include "codec/wav.hpp"
#include "core/stream_ring.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace rakit::audio {

void VoiceSource::start(const SourceStart& start) noexcept {
    *this = VoiceSource();
    kind_ = start.kind;
    loop_ = start.loop;
    switch (start.kind) {
    case SourceKind::decoded:
        decoded_ = start.decoded;
        channel_count_ = decoded_->channel_count();
        sample_rate_ = decoded_->sample_rate();
        break;
    case SourceKind::vorbis:
        decoder_ = start.decoder;
        file_ = start.file;
        file_offset_ = decoder_.header_size();
        channel_count_ = decoder_.channel_count();
        sample_rate_ = decoder_.sample_rate();
        break;
    case SourceKind::stream:
        stream_ = start.stream;
        decoder_ = stream_->decoder;
        block_ = stream_->start_block;
        offset_ = stream_->start_offset;
        channel_count_ = stream_->channel_count;
        sample_rate_ = stream_->sample_rate;
        break;
    }
}

SourceState VoiceSource::resume() noexcept {
    if (!primed_) {
        const Read first = read(now_);
        if (first == Read::starved) {
            return SourceState::starved;
        }
        if (first == Read::end) {
            return SourceState::ended;
        }
        primed_ = true;
        next_needed_ = true;
    }
    for (;;) {
        if (next_needed_) {
            const Read second = read(next_);
            if (second == Read::starved) {
                return SourceState::starved;
            }
            next_valid_ = second == Read::frame;
            if (!next_valid_) {
                next_ = Frame{};
            }
            next_needed_ = false;
        }
        if (pending_ == 0) {
            return SourceState::ready;
        }
        if (!next_valid_) {
            return SourceState::ended;
        }
        now_ = next_;
        --pending_;
        next_needed_ = true;
    }
}

VoiceSource::Read VoiceSource::read(Frame& out) noexcept {
    switch (kind_) {
    case SourceKind::decoded:
        return read_decoded(out);
    case SourceKind::vorbis:
        return read_vorbis(out);
    case SourceKind::stream:
        return stream_->format == StreamFormat::wav ? read_stream_wav(out)
                                                    : read_stream_vorbis(out);
    }
    return Read::end;
}

VoiceSource::Read VoiceSource::read_decoded(Frame& out) noexcept {
    const std::size_t frame_count = decoded_->frame_count();
    if (read_index_ >= frame_count) {
        if (!loop_ || frame_count == 0) {
            return Read::end;
        }
        read_index_ = 0;
    }
    const float* samples = decoded_->samples();
    if (channel_count_ == 2) {
        out = Frame{.left = samples[read_index_ * 2], .right = samples[(read_index_ * 2) + 1]};
    } else {
        out = Frame{.left = samples[read_index_], .right = samples[read_index_]};
    }
    ++read_index_;
    return Read::frame;
}

void VoiceSource::set_window(const codec::VorbisPacket& packet) noexcept {
    window_ = packet.channels;
    window_count_ = packet.frame_count;
    window_index_ = 0;
    pass_frames_ += packet.frame_count;
}

void VoiceSource::window_frame(Frame& out) noexcept {
    const float left = codec::safe_sample(window_[0][window_index_]);
    const float right = channel_count_ == 2 ? codec::safe_sample(window_[1][window_index_]) : left;
    out = Frame{.left = left, .right = right};
    ++window_index_;
}

VoiceSource::Read VoiceSource::read_vorbis(Frame& out) noexcept {
    while (window_index_ >= window_count_) {
        const codec::VorbisPacket packet = file_offset_ < file_.size()
                                               ? decoder_.decode(file_.substr(file_offset_))
                                               : codec::VorbisPacket{};
        if (packet.bytes_used == 0) {
            // The end of the file, or a last packet that is not complete.
            if (!loop_ || pass_frames_ == 0) {
                return Read::end;
            }
            decoder_.restart();
            file_offset_ = decoder_.header_size();
            pass_frames_ = 0;
            continue;
        }
        file_offset_ += packet.bytes_used;
        set_window(packet);
    }
    window_frame(out);
    return Read::frame;
}

std::uint32_t VoiceSource::block_bytes() const noexcept {
    return static_cast<std::uint32_t>(
        stream_->blocks[block_].state.load(std::memory_order_relaxed) & block_state::size_mask);
}

VoiceSource::Bytes VoiceSource::stream_bytes(ByteView& out) noexcept {
    const StreamBlock& block = stream_->blocks[block_];
    const std::uint64_t state = block.state.load(std::memory_order_acquire);
    const std::uint64_t phase = state & block_state::phase_mask;
    if (phase == block_state::failed) {
        return Bytes::failed;
    }
    if (phase != block_state::done) {
        return Bytes::starved;
    }
    const std::uint64_t size = state & block_state::size_mask;
    if (size != block.requested) {
        // A short read in the middle of the file: the host could not read it.
        return Bytes::failed;
    }
    const std::size_t block_size = stream_->block_size;
    std::byte* block_start = stream_->ring.data() + (std::size_t{block_} * block_size);
    out = ByteView{
        .data = reinterpret_cast<const char*>(block_start) + offset_,
        .size = static_cast<std::size_t>(size) - offset_,
        .includes_next = false,
    };
    if (block.pass_end) {
        return Bytes::ok;
    }
    // A block that does not end a pass is full, so the next block follows
    // it in memory: right after it, or in the mirror after the last block.
    const auto next_index = static_cast<std::uint32_t>((block_ + 1) % stream_->blocks.size());
    const StreamBlock& next = stream_->blocks[next_index];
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
        std::memcpy(block_start + block_size, stream_->ring.data(), next_size);
        mirror_valid_ = true;
    }
    out.size += static_cast<std::size_t>(next_size);
    out.includes_next = true;
    return Bytes::ok;
}

void VoiceSource::consume(std::size_t count) noexcept {
    std::size_t offset = offset_ + count;
    for (;;) {
        StreamBlock& block = stream_->blocks[block_];
        // The fields of a block that is not done belong to the game thread.
        const std::uint64_t state = block.state.load(std::memory_order_acquire);
        if ((state & block_state::phase_mask) != block_state::done) {
            break;
        }
        const auto size = static_cast<std::uint32_t>(state & block_state::size_mask);
        if (offset < size || block.pass_end) {
            break;
        }
        // The voice is past this block: the game thread can fill it again.
        block.state.store(block_state::empty, std::memory_order_release);
        if (block_ + 1 == stream_->blocks.size()) {
            mirror_valid_ = false;
        }
        offset -= size;
        block_ = static_cast<std::uint32_t>((block_ + 1) % stream_->blocks.size());
    }
    offset_ = static_cast<std::uint32_t>(offset);
}

bool VoiceSource::at_pass_end() const noexcept {
    const StreamBlock& block = stream_->blocks[block_];
    const std::uint64_t state = block.state.load(std::memory_order_acquire);
    if ((state & block_state::phase_mask) != block_state::done) {
        return false;
    }
    return block.pass_end && offset_ >= (state & block_state::size_mask);
}

VoiceSource::Read VoiceSource::next_pass() noexcept {
    if (!loop_ || pass_frames_ == 0) {
        return Read::end;
    }
    stream_->blocks[block_].state.store(block_state::empty, std::memory_order_release);
    if (block_ + 1 == stream_->blocks.size()) {
        mirror_valid_ = false;
    }
    block_ = static_cast<std::uint32_t>((block_ + 1) % stream_->blocks.size());
    offset_ = 0;
    pass_frames_ = 0;
    window_count_ = 0;
    window_index_ = 0;
    if (stream_->format == StreamFormat::vorbis) {
        decoder_.restart();
    }
    return Read::frame;
}

VoiceSource::Read VoiceSource::skip_to_pass_end() noexcept {
    while (!at_pass_end()) {
        ByteView view;
        const Bytes bytes = stream_bytes(view);
        if (bytes == Bytes::starved) {
            return Read::starved;
        }
        if (bytes == Bytes::failed) {
            return Read::end;
        }
        consume(block_bytes() - offset_);
    }
    return Read::frame;
}

VoiceSource::Read VoiceSource::read_stream_wav(Frame& out) noexcept {
    const codec::WavFormat& format = stream_->wav;
    for (;;) {
        if (at_pass_end()) {
            if (const Read passed = next_pass(); passed != Read::frame) {
                return passed;
            }
            continue;
        }
        ByteView view;
        const Bytes bytes = stream_bytes(view);
        if (bytes == Bytes::starved) {
            return Read::starved;
        }
        if (bytes == Bytes::failed) {
            return Read::end;
        }
        const std::uint64_t position = stream_->blocks[block_].file_offset + offset_;
        if (position + format.block_align > stream_->data_end) {
            // The samples of this pass end here. Bytes after them are other
            // chunks of the file.
            if (!loop_) {
                return Read::end;
            }
            if (const Read skipped = skip_to_pass_end(); skipped != Read::frame) {
                return skipped;
            }
            continue;
        }
        if (view.size < format.block_align) {
            // The frame goes on in the next block, which is late.
            return Read::starved;
        }
        const std::size_t sample_size = format.bits / 8;
        const float left = codec::wav_sample(view.data, format);
        const float right =
            format.channel_count == 2 ? codec::wav_sample(view.data + sample_size, format) : left;
        out = Frame{.left = left, .right = right};
        consume(format.block_align);
        ++pass_frames_;
        return Read::frame;
    }
}

VoiceSource::Read VoiceSource::read_stream_vorbis(Frame& out) noexcept {
    while (window_index_ >= window_count_) {
        if (at_pass_end()) {
            if (const Read passed = next_pass(); passed != Read::frame) {
                return passed;
            }
            continue;
        }
        ByteView view;
        const Bytes bytes = stream_bytes(view);
        if (bytes == Bytes::starved) {
            return Read::starved;
        }
        if (bytes == Bytes::failed) {
            return Read::end;
        }
        const codec::VorbisPacket packet = decoder_.decode(std::string_view(view.data, view.size));
        if (packet.bytes_used == 0) {
            if (view.includes_next) {
                // The packet is larger than a block: the stream cannot play.
                return Read::end;
            }
            if (stream_->blocks[block_].pass_end) {
                // A last packet that is not complete: the pass ends here.
                consume(view.size);
                continue;
            }
            return Read::starved;
        }
        consume(packet.bytes_used);
        set_window(packet);
    }
    window_frame(out);
    return Read::frame;
}

} // namespace rakit::audio
