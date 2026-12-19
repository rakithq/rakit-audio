#include "core/voice_source.hpp"

#include "codec/ima_adpcm.hpp"
#include "codec/vorbis.hpp"
#include "codec/wav.hpp"
#include "core/plugins.hpp"
#include "core/stream_ring.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace rakit::audio {

void VoiceSource::start(const SourceStart& start, bool loop) noexcept {
    *this = VoiceSource();
    kind_ = start.kind;
    loop_ = loop;
    switch (start.kind) {
    case SourceKind::decoded:
        // The mixer reads decoded samples directly.
        exhausted_ = true;
        break;
    case SourceKind::vorbis:
        reader_.start(*start.vorbis, start.reader_memory);
        channel_count_ = start.vorbis->channel_count();
        break;
    case SourceKind::ima:
        ima_sound_ = start.ima;
        channel_count_ = ima_sound_->format.channel_count;
        break;
    case SourceKind::stream:
        stream_ = start.stream;
        decoder_ = stream_->decoder;
        block_ = stream_->start_block;
        offset_ = stream_->start_offset;
        channel_count_ = stream_->channel_count;
        if (stream_->format == StreamFormat::plugin) {
            plugin_type_ = stream_->plugin;
            plugin_info_ = &stream_->plugin_info;
            plugin_voice_ = stream_->plugin_memory.data();
            plugin_frames_ = reinterpret_cast<float*>(stream_->plugin_memory.data() +
                                                      plugin_type_->voice_size());
            seek_plugin(0);
        }
        break;
    case SourceKind::plugin:
        plugin_type_ = start.plugin->type;
        plugin_info_ = &start.plugin->info;
        plugin_data_ = start.plugin->data;
        channel_count_ = plugin_info_->channel_count;
        // A virtual voice has no memory, and decodes nothing.
        if (!start.reader_memory.empty()) {
            plugin_voice_ = start.reader_memory.data();
            plugin_frames_ =
                reinterpret_cast<float*>(start.reader_memory.data() + plugin_type_->voice_size());
            seek_plugin(0);
        }
        break;
    }
}

void VoiceSource::seek_plugin(std::uint64_t frame) noexcept {
    std::uint64_t byte = 0;
    std::uint64_t skip = 0;
    plugin_type_->seek(plugin_voice_, *plugin_info_, frame, byte, skip);
    plugin_cursor_ = static_cast<std::size_t>(std::min<std::uint64_t>(byte, plugin_data_.size()));
    plugin_skip_ = skip;
    packet_frames_ = 0;
    packet_index_ = 0;
}

void VoiceSource::seek(std::uint64_t frame, bool later_pass) noexcept {
    if (frame == 0 && !later_pass) {
        return;
    }
    // The resampler also reads the frame before the play position: start
    // there, and read that frame into the window.
    if (kind_ == SourceKind::ima) {
        seek_ima(frame > 0 ? frame - 1 : ima_sound_->frame_count - 1);
    } else if (kind_ == SourceKind::plugin) {
        seek_plugin(frame > 0 ? frame - 1 : plugin_info_->frame_count - 1);
        // The pass had frames before this one, so a loop goes on after its
        // end.
        pass_frames_ = 1;
    } else {
        const std::uint64_t before = frame > 0 ? frame - 1 : reader_.file().frame_count() - 1;
        const std::uint32_t skipped = reader_.seek(before);
        // The packet with the frame. The pass had frames before it, so a loop
        // goes on after its end.
        pass_frames_ = 1;
        if (next_packet() == Read::frame) {
            packet_index_ = std::min(skipped, packet_frames_);
        }
    }
    std::uint32_t count = 1;
    static_cast<void>(read_run(&window_.front().left, &window_.front().right, count));
}

void VoiceSource::seek_ima(std::uint64_t frame) noexcept {
    // A block starts with its first sample, so decode from its start.
    const std::uint32_t block_frames = ima_sound_->format.block_frames;
    pass_frames_ = frame / block_frames * block_frames;
    ima_frames_left_ = 0;
    Frame skipped;
    while (pass_frames_ < frame) {
        static_cast<void>(read_ima(skipped));
    }
}

SourceRead VoiceSource::read(SourceBuffer& buffer, std::uint32_t advance) noexcept {
    float* const left = buffer.left.data();
    float* const right = buffer.right.data();
    std::ranges::transform(window_, left, &Frame::left);
    std::ranges::transform(window_, right, &Frame::right);
    const std::uint32_t wanted = advance + SourceBuffer::frames_ahead;
    while (!exhausted_ && ahead_ < wanted) {
        std::uint32_t count = wanted - ahead_;
        const Read result = read_run(left + 1 + ahead_, right + 1 + ahead_, count);
        if (result == Read::late) {
            return SourceRead{.frames = ahead_, .ended = false};
        }
        if (result == Read::end) {
            exhausted_ = true;
        } else {
            ahead_ += count;
        }
    }
    if (ahead_ < wanted) {
        // Silence after the last frame.
        const std::size_t silent = wanted - ahead_;
        std::fill_n(left + 1 + ahead_, silent, 0.0F);
        std::fill_n(right + 1 + ahead_, silent, 0.0F);
    }
    return SourceRead{.frames = ahead_, .ended = exhausted_};
}

void VoiceSource::advance(const SourceBuffer& buffer, std::uint32_t frames) noexcept {
    ahead_ -= frames;
    const float* left = buffer.left.data() + frames;
    const float* right = buffer.right.data() + frames;
    // The frame before the play position, and the frames that it has.
    std::size_t known = std::size_t{ahead_} + 1;
    for (Frame& frame : window_) {
        frame = known > 0 ? Frame{.left = *left++, .right = *right++} : Frame{};
        known -= known > 0 ? 1 : 0;
    }
}

VoiceSource::Read VoiceSource::read_run(float* left, float* right, std::uint32_t& count) noexcept {
    if (plugin_type_ != nullptr) {
        if (const Read result = next_plugin_frames(); result != Read::frame) {
            return result;
        }
        count = std::min(count, packet_frames_ - packet_index_);
        const float* from = plugin_frames_ + (std::size_t{packet_index_} * channel_count_);
        for (std::uint32_t frame = 0; frame < count; ++frame) {
            left[frame] = codec::safe_sample(from[std::size_t{frame} * channel_count_]);
            right[frame] = channel_count_ == 2
                               ? codec::safe_sample(from[(std::size_t{frame} * 2) + 1])
                               : left[frame];
        }
        packet_index_ += count;
        return Read::frame;
    }
    if (kind_ == SourceKind::vorbis ||
        (kind_ == SourceKind::stream && stream_->format == StreamFormat::vorbis)) {
        if (const Read result = next_packet(); result != Read::frame) {
            return result;
        }
        count = std::min(count, packet_frames_ - packet_index_);
        codec::copy_safe_samples(&packet_[0][packet_index_], count, left);
        if (channel_count_ == 2) {
            codec::copy_safe_samples(&packet_[1][packet_index_], count, right);
        } else {
            std::copy_n(left, count, right);
        }
        packet_index_ += count;
        return Read::frame;
    }
    const std::uint32_t wanted = count;
    for (count = 0; count < wanted; ++count) {
        Frame frame;
        if (const Read result = read_frame(frame); result != Read::frame) {
            // The frames before it come first; the next read gives the same
            // result again.
            return count > 0 ? Read::frame : result;
        }
        left[count] = frame.left;
        right[count] = frame.right;
    }
    return Read::frame;
}

VoiceSource::Read VoiceSource::read_frame(Frame& out) noexcept {
    switch (kind_) {
    case SourceKind::ima:
        return read_ima(out);
    case SourceKind::stream:
        return read_stream_wav(out);
    case SourceKind::decoded:
    case SourceKind::vorbis:
    case SourceKind::plugin:
        break;
    }
    return Read::end;
}

void VoiceSource::set_packet(const codec::VorbisPacket& packet) noexcept {
    packet_ = packet.channels;
    packet_frames_ = packet.frame_count;
    packet_index_ = 0;
    pass_frames_ += packet.frame_count;
}

VoiceSource::Read VoiceSource::next_packet() noexcept {
    while (packet_index_ >= packet_frames_) {
        const Read result = kind_ == SourceKind::vorbis ? next_file_packet() : next_stream_packet();
        if (result != Read::frame) {
            return result;
        }
    }
    return Read::frame;
}

VoiceSource::Read VoiceSource::next_file_packet() noexcept {
    const codec::VorbisPacket packet = reader_.next();
    if (packet.bytes_used > 0) {
        set_packet(packet);
        return Read::frame;
    }
    // The end of the file, or a last packet that is not complete.
    if (!loop_ || pass_frames_ == 0) {
        return Read::end;
    }
    reader_.seek(0);
    pass_frames_ = 0;
    return Read::frame;
}

VoiceSource::Read VoiceSource::read_ima(Frame& out) noexcept {
    const ImaSound& sound = *ima_sound_;
    if (ima_frames_left_ == 0) {
        // The load gives no IMA ADPCM sound with no frames, so a loop always
        // has frames.
        if (pass_frames_ >= sound.frame_count) {
            if (!loop_) {
                return Read::end;
            }
            pass_frames_ = 0;
        }
        const codec::WavFormat& format = sound.format;
        const auto block = static_cast<std::size_t>(pass_frames_ / format.block_frames);
        ima_.start(sound.samples.data() + (block * format.block_align), format.channel_count);
        ima_frames_left_ = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(format.block_frames, sound.frame_count - pass_frames_));
    }
    ima_frame(out);
    return Read::frame;
}

std::uint32_t VoiceSource::block_bytes() const noexcept {
    return static_cast<std::uint32_t>(
        stream_->blocks[block_].state.load(std::memory_order_relaxed) & block_state::size_mask);
}

VoiceSource::Bytes VoiceSource::stream_bytes(ByteView& out) noexcept {
    const Bytes bytes = view_stream_bytes(out);
    if (bytes == Bytes::failed) {
        failed_ = true;
    }
    return bytes;
}

VoiceSource::Bytes VoiceSource::view_stream_bytes(ByteView& out) noexcept {
    const StreamBlock& block = stream_->blocks[block_];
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
    if (pass_length_ == 0) {
        pass_length_ = pass_frames_;
    }
    pass_frames_ = 0;
    packet_frames_ = 0;
    packet_index_ = 0;
    if (stream_->format == StreamFormat::vorbis) {
        decoder_.restart();
    }
    if (stream_->format == StreamFormat::plugin) {
        seek_plugin(0);
    }
    return Read::frame;
}

VoiceSource::Read VoiceSource::skip_to_pass_end() noexcept {
    while (!at_pass_end()) {
        ByteView view;
        const Bytes bytes = stream_bytes(view);
        if (bytes == Bytes::late) {
            return Read::late;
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
    if (format.code == codec::wav_format_ima_adpcm) {
        return read_stream_ima(out);
    }
    for (;;) {
        if (at_pass_end()) {
            if (const Read passed = next_pass(); passed != Read::frame) {
                return passed;
            }
            continue;
        }
        ByteView view;
        const Bytes bytes = stream_bytes(view);
        if (bytes == Bytes::late) {
            return Read::late;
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
            return Read::late;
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

void VoiceSource::ima_frame(Frame& out) noexcept {
    std::array<float, 2> samples{};
    ima_.next(samples);
    out = Frame{.left = samples[0], .right = channel_count_ == 2 ? samples[1] : samples[0]};
    --ima_frames_left_;
    ++pass_frames_;
}

VoiceSource::Read VoiceSource::read_stream_ima(Frame& out) noexcept {
    const codec::WavFormat& format = stream_->wav;
    while (ima_frames_left_ == 0) {
        if (at_pass_end()) {
            if (const Read passed = next_pass(); passed != Read::frame) {
                return passed;
            }
            continue;
        }
        ByteView view;
        const Bytes bytes = stream_bytes(view);
        if (bytes == Bytes::late) {
            return Read::late;
        }
        if (bytes == Bytes::failed) {
            return Read::end;
        }
        // The next block, which can be a part of a block at the end of the
        // samples, with at most the frames that the pass has left.
        const std::uint64_t position = stream_->blocks[block_].file_offset + offset_;
        const std::uint64_t size = std::min<std::uint64_t>(
            format.block_align, stream_->data_end - std::min(position, stream_->data_end));
        const std::uint64_t frames = std::min<std::uint64_t>(
            codec::ima_partial_block_frames(static_cast<std::size_t>(size), format.channel_count),
            stream_->frame_count - std::min(pass_frames_, stream_->frame_count));
        if (frames == 0) {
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
        if (view.size < size) {
            // The block goes on in the next stream block, which is late. A
            // block is never larger than one stream block (the header read
            // refuses such a file), so it fits in this block and the next.
            return Read::late;
        }
        ima_.start(view.data, format.channel_count);
        ima_frames_left_ = static_cast<std::uint32_t>(frames);
        ima_block_size_ = static_cast<std::uint32_t>(size);
    }
    ima_frame(out);
    if (ima_frames_left_ == 0) {
        // The block is done: the ring can fill its bytes again.
        consume(ima_block_size_);
    }
    return Read::frame;
}

VoiceSource::Read VoiceSource::next_plugin_frames() noexcept {
    while (packet_index_ >= packet_frames_) {
        const Read result =
            kind_ == SourceKind::plugin ? decode_plugin_file() : decode_plugin_stream();
        if (result != Read::frame) {
            return result;
        }
    }
    return Read::frame;
}

void VoiceSource::set_plugin_frames(std::uint32_t count) noexcept {
    pass_frames_ += count;
    if (plugin_skip_ >= count) {
        plugin_skip_ -= count;
        packet_frames_ = 0;
        packet_index_ = 0;
        return;
    }
    packet_frames_ = count;
    packet_index_ = static_cast<std::uint32_t>(plugin_skip_);
    plugin_skip_ = 0;
}

VoiceSource::Read VoiceSource::decode_plugin_file() noexcept {
    const std::string_view bytes = plugin_data_.substr(plugin_cursor_);
    std::size_t used = 0;
    const std::uint32_t count =
        plugin_type_->decode(plugin_voice_, *plugin_info_, bytes, plugin_frames_, used);
    if (used > bytes.size() || count > max_decoder_frames) {
        // A broken plug-in: the sound ends.
        return Read::end;
    }
    plugin_cursor_ += used;
    if (count > 0) {
        set_plugin_frames(count);
        return Read::frame;
    }
    if (used > 0) {
        return Read::frame;
    }
    // The plug-in has no more frames: the pass ends.
    if (!loop_ || pass_frames_ == 0) {
        return Read::end;
    }
    seek_plugin(0);
    pass_frames_ = 0;
    return Read::frame;
}

VoiceSource::Read VoiceSource::decode_plugin_stream() noexcept {
    if (at_pass_end()) {
        return next_pass();
    }
    ByteView view;
    const Bytes bytes = stream_bytes(view);
    if (bytes == Bytes::late) {
        return Read::late;
    }
    if (bytes == Bytes::failed) {
        return Read::end;
    }
    // The encoded audio of this pass ends at data_end. Bytes after it are
    // other parts of the file.
    const std::uint64_t position = stream_->blocks[block_].file_offset + offset_;
    const std::uint64_t left = stream_->data_end - std::min(position, stream_->data_end);
    const auto size = static_cast<std::size_t>(std::min<std::uint64_t>(view.size, left));
    if (size == 0) {
        if (!loop_) {
            return Read::end;
        }
        return skip_to_pass_end();
    }
    std::size_t used = 0;
    const std::uint32_t count = plugin_type_->decode(
        plugin_voice_, *plugin_info_, std::string_view(view.data, size), plugin_frames_, used);
    if (used > size || count > max_decoder_frames) {
        return Read::end;
    }
    consume(used);
    if (count > 0) {
        set_plugin_frames(count);
        return Read::frame;
    }
    if (used > 0) {
        return Read::frame;
    }
    if (size == left) {
        // The plug-in cannot use the last bytes of the encoded audio.
        consume(size);
        return Read::frame;
    }
    if (view.includes_next) {
        // The plug-in needs more than a block: the stream cannot play.
        return Read::end;
    }
    return Read::late;
}

VoiceSource::Read VoiceSource::next_stream_packet() noexcept {
    if (at_pass_end()) {
        return next_pass();
    }
    ByteView view;
    const Bytes bytes = stream_bytes(view);
    if (bytes == Bytes::late) {
        return Read::late;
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
            return Read::frame;
        }
        return Read::late;
    }
    consume(packet.bytes_used);
    set_packet(packet);
    return Read::frame;
}

} // namespace rakit::audio
