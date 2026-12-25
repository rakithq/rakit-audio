#include "core/voice_source.hpp"

#include "codec/ima_adpcm.hpp"
#include "codec/mp3_file.hpp"
#include "codec/vorbis.hpp"
#include "codec/wav.hpp"
#include "core/plugins.hpp"
#include "core/stream_ending.hpp"
#include "core/stream_ring.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

namespace rakit::audio {

namespace {

// Splits interleaved frames. A mono sound plays the same on both sides.
void split_channels(const float* from, std::uint32_t channel_count, std::uint32_t count,
                    float* left, float* right) noexcept {
    for (std::uint32_t frame = 0; frame < count; ++frame) {
        left[frame] = from[0];
        right[frame] = from[channel_count - 1];
        from += channel_count;
    }
}

} // namespace

void VoiceSource::start(const SourceStart& start, bool loop, std::uint64_t frame,
                        bool later_pass) noexcept {
    *this = VoiceSource();
    kind_ = start.kind;
    loop_ = loop;
    loop_start_ = start.loop_start;
    loop_end_ = start.loop_end;
    pads_ = start.pads && loop;
    frame_count_ = start.frame_count;
    switch (start.kind) {
    case SourceKind::decoded:
        decoded_ = start.decoded;
        channel_count_ = decoded_->channel_count();
        break;
    case SourceKind::vorbis:
        reader_.start(*start.vorbis, start.reader_memory);
        channel_count_ = start.vorbis->channel_count();
        break;
    case SourceKind::mp3:
        mp3_reader_.start(*start.mp3, start.reader_memory);
        channel_count_ = start.mp3->channel_count();
        break;
    case SourceKind::ima:
        ima_sound_ = start.ima;
        channel_count_ = ima_sound_->format.channel_count;
        loop_end_ = start.pass_end;
        break;
    case SourceKind::stream:
        stream_ = start.stream;
        decoder_ = stream_->decoder;
        block_ = stream_->start_block;
        offset_ = stream_->start_offset;
        channel_count_ = stream_->channel_count;
        reads_before_ = frame > 0;
        frame_ = reads_before_ ? frame - 1 : 0;
        skip_ = stream_->start_skip;
        if (stream_->format == StreamFormat::plugin) {
            plugin_type_ = stream_->plugin;
            plugin_info_ = &stream_->plugin_info;
            plugin_voice_ = stream_->plugin_memory.data();
            plugin_frames_ = reinterpret_cast<float*>(stream_->plugin_memory.data() +
                                                      plugin_type_->voice_size());
            seek_plugin(frame_);
        } else if (stream_->format == StreamFormat::wav) {
            // The frames to skip are frames of the first IMA ADPCM block.
            frame_ -= skip_;
            loop_end_ = start.pass_end;
        }
        return;
    case SourceKind::plugin:
        plugin_type_ = start.plugin->type;
        plugin_info_ = &start.plugin->info;
        plugin_data_ = start.plugin->data;
        channel_count_ = plugin_info_->channel_count;
        plugin_voice_ = start.reader_memory.data();
        plugin_frames_ =
            reinterpret_cast<float*>(start.reader_memory.data() + plugin_type_->voice_size());
        break;
    }
    // The resampler also reads the frame before the play position: start
    // there, and read that frame into the window.
    const std::uint64_t pass_start = later_pass ? loop_start_ : 0;
    if (frame == 0 && !later_pass) {
        if (kind_ == SourceKind::plugin) {
            seek_plugin(0);
        }
        return;
    }
    if (frame > pass_start) {
        reads_before_ = true;
        seek(frame - 1);
        return;
    }
    // It is in another pass, also when the loop ended since.
    std::uint32_t count = 1;
    seek(start.pass_end - 1);
    exhausted_ = read_run(&window_.front().left, &window_.front().right, count) == Read::end;
    seek(frame);
}

void VoiceSource::seek(std::uint64_t frame) noexcept {
    packet_frames_ = 0;
    packet_index_ = 0;
    pass_frames_ = 0;
    if (kind_ == SourceKind::ima) {
        seek_ima(frame);
    } else if (kind_ == SourceKind::plugin) {
        seek_plugin(frame);
    } else if (kind_ == SourceKind::vorbis) {
        skip_ = reader_.seek(frame);
    } else if (kind_ == SourceKind::mp3) {
        skip_ = mp3_reader_.seek(frame);
    }
    frame_ = frame;
}

void VoiceSource::seek_plugin(std::uint64_t frame) noexcept {
    std::uint64_t byte = 0;
    std::uint64_t skip = 0;
    plugin_type_->seek(plugin_voice_, *plugin_info_, frame, byte, skip);
    plugin_cursor_ = static_cast<std::size_t>(std::min<std::uint64_t>(byte, plugin_data_.size()));
    skip_ = skip;
    packet_frames_ = 0;
    packet_index_ = 0;
}

void VoiceSource::seek_ima(std::uint64_t frame) noexcept {
    // A block starts with its first sample, so decode from its start.
    const std::uint32_t block_frames = ima_sound_->format.block_frames;
    frame_ = frame / block_frames * block_frames;
    ima_frames_left_ = 0;
    Frame skipped;
    while (frame_ < frame) {
        static_cast<void>(read_ima(skipped));
    }
}

void VoiceSource::leave_loop(std::uint64_t frame, std::uint64_t loop_end,
                             std::uint32_t behind) noexcept {
    if (kind_ != SourceKind::stream) {
        loop_ = false;
        if (frame + ahead_ > loop_end) {
            ahead_ = static_cast<std::uint32_t>(loop_end - frame);
            seek(loop_end);
        }
        return;
    }
    // Only a source that ended a pass has a sound length. The mixer does not
    // know each stream length, so the frame of the source tells the pass.
    const bool has_next_pass = sound_length_ > 0 && frame_ < loop_start_ + ahead_;
    if (!has_next_pass && loop_end <= frame_ + behind && loop_end + ahead_ <= frame_ + behind) {
        // The host is late: the play position is in the next pass already, and
        // the source has no frame of it.
        leaves_next_pass_ = true;
        return;
    }
    // The frames of the next pass. A block can start before the loop start.
    const std::uint64_t next_frames = frame_ - std::min(frame_, loop_start_);
    if (!has_next_pass || next_frames + behind >= ahead_) {
        // The end of the bytes ends a pass with no known end.
        leaves_loop_ = true;
        loop_ = loop_end_ > 0;
        return;
    }
    ahead_ -= static_cast<std::uint32_t>(next_frames);
    if (loop_end_ > 0) {
        enter_ending(0);
    } else {
        loop_ = false;
        exhausted_ = true;
    }
}

void VoiceSource::cross_to_ending(std::uint64_t ending, std::uint32_t cross_frames) noexcept {
    ending_ = ending;
    cross_frames_ = cross_frames;
    if (const StreamEnding* kept = kind_ == SourceKind::stream ? stream_->ending : nullptr;
        kept != nullptr) {
        // The ring needs time after the crossfade.
        const auto rest = static_cast<std::uint32_t>(kept->rest_samples / channel_count_);
        cross_frames_ = std::min(cross_frames_, kept->whole ? kept->frames : kept->frames - rest);
    }
    if (reads_before_) {
        reads_before_ = false;
        read_all(&window_.front().left, &window_.front().right, 1);
    }
    // The frames that the source read already are the first ones of the
    // crossfade.
    const std::uint64_t loop_frame = frame_;
    std::array<float, SourceBuffer::frames_ahead> left{};
    std::array<float, SourceBuffer::frames_ahead> right{};
    const std::uint32_t count = read_ending(left.data(), right.data(), ahead_);
    for (std::uint32_t index = 0; index < ahead_; ++index) {
        const float share = ending_share(index);
        Frame& frame = std::span(window_)[index + 1];
        frame.left += (std::span(left)[index] - frame.left) * share;
        frame.right += (std::span(right)[index] - frame.right) * share;
    }
    cross_index_ = ahead_;
    if (cross_index_ < cross_frames_) {
        return_to_loop(loop_frame);
        return;
    }
    cross_frames_ = 0;
    // An ending of 1 or 2 frames ends in the window.
    ahead_ = count;
}

std::uint32_t VoiceSource::read_ending(float* left, float* right, std::uint32_t count) noexcept {
    if (kind_ != SourceKind::stream) {
        loop_ = false;
        seek(ending_ + cross_index_);
        return read_all(left, right, count);
    }
    if (cross_index_ + count >= cross_frames_) {
        // The last frames of the crossfade: the stream stays in its ending.
        enter_ending(cross_index_);
        return read_all(left, right, count);
    }
    std::fill_n(left, count, 0.0F);
    std::fill_n(right, count, 0.0F);
    // The crossfade is not longer than the kept frames.
    const std::uint32_t copied = stream_->ending != nullptr ? count : 0;
    copy_ending(cross_index_, copied, left, right);
    return copied;
}

void VoiceSource::return_to_loop(std::uint64_t frame) noexcept {
    if (kind_ != SourceKind::stream) {
        loop_ = true;
        seek(frame);
    }
}

void VoiceSource::enter_ending(std::uint32_t index) noexcept {
    loop_ = false;
    leaves_loop_ = false;
    plays_ending_ = true;
    ending_index_ = index;
    frame_ = loop_end_ + index;
    sound_length_ = 0;
    ima_frames_left_ = 0;
    // The host may still write into the blocks: the game thread waits for it.
    stream_->ring_use.store(RingUse::left, std::memory_order_release);
}

void VoiceSource::copy_ending(std::uint32_t index, std::uint32_t count, float* left,
                              float* right) const noexcept {
    if (count == 0) {
        return;
    }
    const float* from =
        stream_->ending->samples.subspan(std::size_t{index} * channel_count_).data();
    split_channels(from, channel_count_, count, left, right);
}

VoiceSource::Read VoiceSource::read_stream_ending(float* left, float* right,
                                                  std::uint32_t& count) noexcept {
    const std::uint32_t kept = stream_->ending != nullptr ? stream_->ending->frames : 0;
    if (ending_index_ < kept) {
        count = std::min(count, kept - ending_index_);
        copy_ending(ending_index_, count, left, right);
        ending_index_ += count;
        frame_ += count;
        return Read::frame;
    }
    if (!stream_->ending_goes_on) {
        return Read::end;
    }
    if (stream_->ring_use.load(std::memory_order_acquire) != RingUse::ending) {
        return Read::late;
    }
    plays_ending_ = false;
    block_ = 0;
    offset_ = 0;
    mirror_valid_ = false;
    start_part(stream_->ending_frame, stream_->ending_skip, stream_->ending_state);
    return read_on(left, right, count);
}

std::uint32_t VoiceSource::read_all(float* left, float* right, std::uint32_t count) noexcept {
    std::uint32_t done = 0;
    while (done < count) {
        std::uint32_t read = count - done;
        if (read_run(left + done, right + done, read) != Read::frame) {
            std::fill_n(left + done, count - done, 0.0F);
            std::fill_n(right + done, count - done, 0.0F);
            break;
        }
        done += read;
    }
    return done;
}

VoiceSource::Read VoiceSource::read_crossfade(SourceBuffer& buffer, std::uint32_t first,
                                              std::uint32_t& count) noexcept {
    count = std::min(count, cross_frames_ - cross_index_);
    float* const left = buffer.left.data() + first;
    float* const right = buffer.right.data() + first;
    read_all(left, right, count);
    // The decoder of a sound in memory plays both parts in turns: a jump costs
    // what the jump of a loop costs.
    const std::uint64_t loop_frame = frame_;
    float* const ending_left = buffer.ending_left.data();
    float* const ending_right = buffer.ending_right.data();
    read_ending(ending_left, ending_right, count);
    for (std::uint32_t frame = 0; frame < count; ++frame) {
        const float share = ending_share(cross_index_ + frame);
        left[frame] += (ending_left[frame] - left[frame]) * share;
        right[frame] += (ending_right[frame] - right[frame]) * share;
    }
    cross_index_ += count;
    if (cross_index_ < cross_frames_) {
        return_to_loop(loop_frame);
    } else {
        cross_frames_ = 0;
    }
    return Read::frame;
}

SourceRead VoiceSource::read(SourceBuffer& buffer, std::uint32_t advance) noexcept {
    float* const left = buffer.left.data();
    float* const right = buffer.right.data();
    if (reads_before_) {
        std::uint32_t count = 1;
        const Read result = read_run(&window_.front().left, &window_.front().right, count);
        if (result == Read::late) {
            return SourceRead{.frames = 0, .ended = false};
        }
        reads_before_ = false;
        exhausted_ = result == Read::end;
    }
    std::ranges::transform(window_, left, &Frame::left);
    std::ranges::transform(window_, right, &Frame::right);
    const std::uint32_t wanted = advance + SourceBuffer::frames_ahead;
    while (!exhausted_ && ahead_ < wanted) {
        std::uint32_t count = wanted - ahead_;
        const Read result = cross_frames_ > 0
                                ? read_crossfade(buffer, 1 + ahead_, count)
                                : read_run(left + 1 + ahead_, right + 1 + ahead_, count);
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
    if (loop_ && loop_end_ > 0 && frame_ >= loop_end_) {
        if (leaves_loop_) {
            enter_ending(0);
        } else if (const Read result = jump(); result != Read::frame) {
            return result;
        }
    }
    if (pads_) {
        return read_padded(left, right, count);
    }
    return plays_ending_ ? read_stream_ending(left, right, count) : read_on(left, right, count);
}

VoiceSource::Read VoiceSource::read_padded(float* left, float* right,
                                           std::uint32_t& count) noexcept {
    const std::uint32_t wanted = frames_left(count);
    // A Vorbis file can give some frames after its length.
    in_silence_ = in_silence_ || (frame_count_ > 0 && frame_ >= frame_count_);
    if (!in_silence_) {
        if (frame_count_ > 0) {
            count =
                static_cast<std::uint32_t>(std::min<std::uint64_t>(count, frame_count_ - frame_));
        }
        const Read result = read_on(left, right, count);
        if (result != Read::end || failed_) {
            return result;
        }
        in_silence_ = true;
    }
    count = wanted;
    std::fill_n(left, count, 0.0F);
    std::fill_n(right, count, 0.0F);
    frame_ += count;
    return Read::frame;
}

std::uint32_t VoiceSource::frames_left(std::uint32_t count) const noexcept {
    if (!loop_ || loop_end_ <= frame_) {
        return count;
    }
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(count, loop_end_ - frame_));
}

VoiceSource::Read VoiceSource::jump() noexcept {
    in_silence_ = false;
    if (kind_ != SourceKind::stream) {
        seek(loop_start_);
        return Read::frame;
    }
    // The rest of the last packet or block, and the bytes up to the end of
    // the pass, are after the loop.
    packet_frames_ = 0;
    packet_index_ = 0;
    if (ima_frames_left_ > 0) {
        ima_frames_left_ = 0;
        consume(ima_block_size_);
    }
    if (const Read skipped = skip_to_pass_end(); skipped != Read::frame) {
        return skipped;
    }
    return next_pass();
}

VoiceSource::Read VoiceSource::drop_frames() noexcept {
    for (; skip_ > 0; --skip_) {
        Frame dropped;
        if (const Read result = read_frame(dropped); result != Read::frame) {
            return result;
        }
    }
    return Read::frame;
}

VoiceSource::Read VoiceSource::read_decoded(float* left, float* right,
                                            std::uint32_t& count) noexcept {
    const std::uint64_t frame_count = decoded_->frame_count();
    if (frame_ >= frame_count) {
        return Read::end;
    }
    count = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(frames_left(count), frame_count - frame_));
    const float* from = decoded_->samples() + (frame_ * channel_count_);
    split_channels(from, channel_count_, count, left, right);
    frame_ += count;
    return Read::frame;
}

void VoiceSource::read_interleaved(float* left, float* right, std::uint32_t& count) noexcept {
    count = std::min(frames_left(count), packet_frames_ - packet_index_);
    const float* from = interleaved_ + (std::size_t{packet_index_} * channel_count_);
    for (std::uint32_t frame = 0; frame < count; ++frame) {
        left[frame] = codec::safe_sample(from[std::size_t{frame} * channel_count_]);
        right[frame] = channel_count_ == 2 ? codec::safe_sample(from[(std::size_t{frame} * 2) + 1])
                                           : left[frame];
    }
    packet_index_ += count;
    frame_ += count;
}

VoiceSource::Read VoiceSource::read_on(float* left, float* right, std::uint32_t& count) noexcept {
    if (kind_ == SourceKind::decoded) {
        return read_decoded(left, right, count);
    }
    if (plugin_type_ != nullptr) {
        if (const Read result = next_plugin_frames(); result != Read::frame) {
            return result;
        }
        read_interleaved(left, right, count);
        return Read::frame;
    }
    if (kind_ == SourceKind::mp3) {
        if (const Read result = next_mp3_packet(); result != Read::frame) {
            return result;
        }
        read_interleaved(left, right, count);
        return Read::frame;
    }
    if (kind_ == SourceKind::vorbis ||
        (kind_ == SourceKind::stream && stream_->format == StreamFormat::vorbis)) {
        if (const Read result = next_packet(); result != Read::frame) {
            return result;
        }
        count = std::min(frames_left(count), packet_frames_ - packet_index_);
        codec::copy_safe_samples(&packet_[0][packet_index_], count, left);
        if (channel_count_ == 2) {
            codec::copy_safe_samples(&packet_[1][packet_index_], count, right);
        } else {
            std::copy_n(left, count, right);
        }
        packet_index_ += count;
        frame_ += count;
        return Read::frame;
    }
    if (const Read result = drop_frames(); result != Read::frame) {
        return result;
    }
    const std::uint32_t wanted = frames_left(count);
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
    case SourceKind::mp3:
        break;
    }
    return Read::end;
}

void VoiceSource::set_packet(std::uint32_t count) noexcept {
    const auto skipped = static_cast<std::uint32_t>(std::min<std::uint64_t>(skip_, count));
    skip_ -= skipped;
    packet_frames_ = count;
    packet_index_ = skipped;
    // A pass with only frames to skip gives no frame.
    pass_frames_ += count - skipped;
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
        packet_ = packet.channels;
        set_packet(packet.frame_count);
        return Read::frame;
    }
    // The end of the file, or a last packet that is not complete.
    return end_file();
}

VoiceSource::Read VoiceSource::next_mp3_packet() noexcept {
    while (packet_index_ >= packet_frames_) {
        const codec::Mp3Packet packet = mp3_reader_.next();
        if (packet.frame_count > 0) {
            interleaved_ = packet.samples;
            set_packet(packet.frame_count);
        } else if (const Read result = end_file(); result != Read::frame) {
            return result;
        }
    }
    return Read::frame;
}

VoiceSource::Read VoiceSource::end_file() noexcept {
    if (!loop_ || pads_ || pass_frames_ == 0) {
        return Read::end;
    }
    seek(loop_start_);
    return Read::frame;
}

VoiceSource::Read VoiceSource::read_ima(Frame& out) noexcept {
    const ImaSound& sound = *ima_sound_;
    if (ima_frames_left_ == 0) {
        // A loop goes back before this (read_run()).
        if (frame_ >= sound.frame_count) {
            return Read::end;
        }
        const codec::WavFormat& format = sound.format;
        const auto block = static_cast<std::size_t>(frame_ / format.block_frames);
        ima_.start(sound.samples.data() + (block * format.block_align), format.channel_count);
        ima_frames_left_ = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(format.block_frames, sound.frame_count - frame_));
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
    if (!loop_ || leaves_loop_ || pass_frames_ == 0) {
        return Read::end;
    }
    stream_->blocks[block_].state.store(block_state::empty, std::memory_order_release);
    if (block_ + 1 == stream_->blocks.size()) {
        mirror_valid_ = false;
    }
    block_ = static_cast<std::uint32_t>((block_ + 1) % stream_->blocks.size());
    offset_ = 0;
    if (sound_length_ == 0) {
        sound_length_ = frame_;
    }
    start_part(loop_start_, stream_->loop_skip, stream_->loop_state);
    if (leaves_next_pass_) {
        leaves_next_pass_ = false;
        leaves_loop_ = true;
        loop_ = loop_end_ > 0;
    }
    return Read::frame;
}

void VoiceSource::start_part(std::uint64_t frame, std::uint64_t skip,
                             std::span<const std::byte> state) noexcept {
    pass_frames_ = 0;
    frame_ = frame;
    skip_ = skip;
    packet_frames_ = 0;
    packet_index_ = 0;
    switch (stream_->format) {
    case StreamFormat::wav:
        frame_ -= skip_;
        break;
    case StreamFormat::vorbis:
        if (state.empty()) {
            decoder_.restart();
        } else {
            decoder_.restore(state);
        }
        break;
    case StreamFormat::plugin:
        seek_plugin(frame);
        break;
    }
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
            if (const Read passed = end_bytes(); passed != Read::frame) {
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
        ++frame_;
        return Read::frame;
    }
}

void VoiceSource::ima_frame(Frame& out) noexcept {
    std::array<float, 2> samples{};
    ima_.next(samples);
    out = Frame{.left = samples[0], .right = channel_count_ == 2 ? samples[1] : samples[0]};
    --ima_frames_left_;
    ++pass_frames_;
    ++frame_;
}

VoiceSource::Read VoiceSource::read_stream_ima(Frame& out) noexcept {
    const codec::WavFormat& format = stream_->wav;
    while (ima_frames_left_ == 0) {
        if (at_pass_end()) {
            if (const Read passed = end_bytes(); passed != Read::frame) {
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
            stream_->frame_count - std::min(frame_, stream_->frame_count));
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
    interleaved_ = plugin_frames_;
    while (packet_index_ >= packet_frames_) {
        const Read result =
            kind_ == SourceKind::plugin ? decode_plugin_file() : decode_plugin_stream();
        if (result != Read::frame) {
            return result;
        }
    }
    return Read::frame;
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
        set_packet(count);
        return Read::frame;
    }
    if (used > 0) {
        return Read::frame;
    }
    // The plug-in has no more frames: the pass ends.
    return end_file();
}

VoiceSource::Read VoiceSource::decode_plugin_stream() noexcept {
    if (at_pass_end()) {
        return end_bytes();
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
        set_packet(count);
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
        return end_bytes();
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
    packet_ = packet.channels;
    set_packet(packet.frame_count);
    return Read::frame;
}

} // namespace rakit::audio
