#include "codec/mp3_file.hpp"

#include "rkau_build_options.h"

#include "codec/mp3_dec.h"
#include "codec/riff.hpp"
#include "codec/wav.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <span>
#include <string_view>
#include <utility>

namespace rakit::audio::codec {

Mp3File::~Mp3File() {
    if (places_ != nullptr) {
        allocator_.deallocate_array(places_, place_count_, tag_);
    }
}

Mp3File::Mp3File(Mp3File&& other) noexcept : Mp3File() {
    *this = std::move(other);
}

Mp3File& Mp3File::operator=(Mp3File&& other) noexcept {
    std::swap(allocator_, other.allocator_);
    std::swap(tag_, other.tag_);
    std::swap(places_, other.places_);
    std::swap(place_count_, other.place_count_);
    std::swap(bytes_, other.bytes_);
    std::swap(packet_frames_, other.packet_frames_);
    std::swap(first_frame_, other.first_frame_);
    std::swap(frame_count_, other.frame_count_);
    std::swap(channel_count_, other.channel_count_);
    std::swap(sample_rate_, other.sample_rate_);
    return *this;
}

#if RKAU_MP3

namespace {

constexpr std::size_t header_size = RAKIT_AUDIO_MP3_HEADER_SIZE;
constexpr std::size_t not_found = std::string_view::npos;
// The alignment of the parts of the reader memory.
constexpr std::size_t memory_alignment = 16;

constexpr std::string_view no_audio_message = "the file has no MP3 audio";

const unsigned char* unsigned_bytes(std::string_view bytes, std::size_t offset) noexcept {
    return reinterpret_cast<const unsigned char*>(bytes.data()) + offset;
}

std::uint32_t byte_at(std::string_view bytes, std::size_t offset) noexcept {
    return static_cast<unsigned char>(bytes[offset]);
}

// Reads the frame header at `offset`, when there is one.
bool read_header(std::string_view bytes, std::size_t offset, RakitAudioMp3Header& out) noexcept {
    return offset <= bytes.size() && bytes.size() - offset >= header_size &&
           rakit_audio_mp3_read_header(unsigned_bytes(bytes, offset), &out) != 0;
}

// The same, for a frame that can be in one sound with the frames of `kind`.
// The bit rate and the stereo mode can change from frame to frame.
bool read_same_header(std::string_view bytes, std::size_t offset, const RakitAudioMp3Header& kind,
                      RakitAudioMp3Header& out) noexcept {
    // Each version of MPEG has its own sample rates.
    return read_header(bytes, offset, out) && out.sample_rate == kind.sample_rate &&
           out.channel_count == kind.channel_count;
}

// The offset of the next byte from `offset` on that can start a header.
std::size_t find_sync(std::string_view bytes, std::size_t offset) noexcept {
    return bytes.find('\xFF', offset);
}

// The size of an ID3v2 tag at the start of `bytes`, or 0 when there is none or
// its size is not possible.
std::size_t id3v2_size(std::string_view bytes) noexcept {
    constexpr std::size_t tag_header_size = 10;
    constexpr std::size_t flags_offset = 5;
    constexpr std::size_t size_offset = 6;
    constexpr std::uint32_t footer_flag = 0x10;
    if (bytes.size() < tag_header_size || !bytes.starts_with("ID3")) {
        return 0;
    }
    // Each byte of the size has 7 bits.
    std::size_t size = 0;
    for (std::size_t index = size_offset; index < tag_header_size; ++index) {
        constexpr std::uint32_t top_bit = 0x80;
        constexpr unsigned size_bits = 7;
        const std::uint32_t value = byte_at(bytes, index);
        if (value >= top_bit) {
            return 0;
        }
        size = (size << size_bits) | value;
    }
    size += tag_header_size;
    if ((byte_at(bytes, flags_offset) & footer_flag) != 0) {
        size += tag_header_size;
    }
    return size <= bytes.size() ? size : 0;
}

// The size of an APE tag whose header or footer is at the start of `mark`,
// without the header, or 0.
constexpr std::size_t ape_mark_size = 32;
std::size_t ape_size(std::string_view mark) noexcept {
    constexpr std::size_t size_offset = 12;
    if (mark.size() < ape_mark_size || !mark.starts_with("APETAGEX")) {
        return 0;
    }
    return read_u32(mark, size_offset);
}

// The bytes of the tags in front of the audio.
std::size_t leading_tags_size(std::string_view bytes) noexcept {
    std::size_t offset = 0;
    for (;;) {
        const std::string_view rest = bytes.substr(offset);
        std::size_t size = id3v2_size(rest);
        if (const std::size_t ape = ape_size(rest); ape > 0) {
            size = ape <= rest.size() - ape_mark_size ? ape_mark_size + ape : 0;
        }
        if (size == 0) {
            return offset;
        }
        offset += size;
    }
}

// `bytes` without the tags after the audio. A last frame that is cut would else
// end in them.
std::string_view without_trailing_tags(std::string_view bytes) noexcept {
    constexpr std::size_t id3v1_size = 128;
    constexpr std::size_t flags_offset = 20;
    constexpr std::uint32_t has_header = 0x80000000U;
    for (;;) {
        std::size_t size = 0;
        if (bytes.size() >= id3v1_size &&
            bytes.substr(bytes.size() - id3v1_size).starts_with("TAG")) {
            size = id3v1_size;
        } else if (bytes.size() >= ape_mark_size) {
            const std::string_view footer = bytes.substr(bytes.size() - ape_mark_size);
            size = ape_size(footer);
            if (size > 0 && size <= bytes.size() &&
                (read_u32(footer, flags_offset) & has_header) != 0) {
                size += ape_mark_size;
            }
        }
        if (size == 0 || size > bytes.size()) {
            return bytes;
        }
        bytes.remove_suffix(size);
    }
}

// The offset of the first frame from `offset` on, or not_found. Two bytes of
// other data look like a header now and then, so more than one header in a row
// must fit: three, or two when the file ends after them.
std::size_t find_first_frame(std::string_view bytes, std::size_t offset,
                             RakitAudioMp3Header& out) noexcept {
    RakitAudioMp3Header first{};
    for (std::size_t start = find_sync(bytes, offset); start != not_found;
         start = find_sync(bytes, start + 1)) {
        RakitAudioMp3Header second{};
        RakitAudioMp3Header third{};
        if (!read_header(bytes, start, first) ||
            !read_same_header(bytes, start + first.size, first, second)) {
            continue;
        }
        const std::size_t end = start + first.size + second.size;
        if (end == bytes.size() || read_same_header(bytes, end, first, third)) {
            out = first;
            return start;
        }
    }
    return not_found;
}

// The audio of a file: the bytes up to the tags at its end, and its first frame.
struct Mp3Audio {
    std::string_view bytes;
    std::size_t first = 0;
    RakitAudioMp3Header header{};
};

bool find_audio(std::string_view file, Mp3Audio& out) noexcept {
    out.bytes = without_trailing_tags(file);
    const std::size_t tags = leading_tags_size(out.bytes);
    out.first = find_first_frame(out.bytes, tags, out.header);
    if (tags > 0 && out.first != tags) {
        // The size of a tag is wrong: the audio can start before its end.
        constexpr std::size_t smallest_tag = 10;
        out.first = find_first_frame(out.bytes, smallest_tag, out.header);
    }
    return out.first != not_found;
}

// What the header frame of an encoder tells. This frame has no sound.
struct EncoderHeader {
    bool found = false;
    // The count of the frames after it, or 0 when it does not tell it.
    std::uint32_t frame_count = 0;
    // The frames of silence that the encoder added at the start and at the end.
    bool has_silence = false;
    std::uint32_t delay = 0;
    std::uint32_t padding = 0;
};

// A big-endian number.
std::uint32_t read_number(std::string_view bytes, std::size_t offset, std::size_t size) noexcept {
    constexpr unsigned bits_per_byte = 8;
    std::uint32_t value = 0;
    for (std::size_t index = 0; index < size; ++index) {
        value = (value << bits_per_byte) | byte_at(bytes, offset + index);
    }
    return value;
}

// Reads the Xing or Info header `tag`, which starts with its name: flags, the
// fields that they tell, and the part that LAME added.
void read_xing_header(std::string_view tag, EncoderHeader& out) noexcept {
    constexpr std::size_t number_size = 4;
    constexpr std::size_t flags_offset = 4;
    constexpr std::size_t seek_table_size = 100;
    constexpr std::uint32_t has_frames = 1;
    // The sizes of the fields in the order of their flags.
    constexpr std::array<std::size_t, 4> field_sizes{
        number_size,
        number_size,
        seek_table_size,
        number_size,
    };
    out.found = true;
    std::size_t offset = flags_offset + number_size;
    if (tag.size() < offset) {
        return;
    }
    const std::uint32_t flags = read_number(tag, flags_offset, number_size);
    std::uint32_t flag = has_frames;
    for (const std::size_t size : field_sizes) {
        if ((flags & flag) != 0) {
            if (tag.size() - offset < size) {
                return;
            }
            if (flag == has_frames) {
                out.frame_count = read_number(tag, offset, number_size);
            }
            offset += size;
        }
        flag <<= 1U;
    }
    // The text of the encoder, then the silence as two numbers of 12 bits.
    constexpr std::size_t silence_offset = 21;
    constexpr std::size_t silence_size = 3;
    constexpr unsigned padding_bits = 12;
    constexpr std::uint32_t padding_mask = 0xFFF;
    const std::string_view lame = tag.substr(offset);
    if (lame.size() < silence_offset + silence_size ||
        !(lame.starts_with("LAME") || lame.starts_with("Lavf") || lame.starts_with("Lavc"))) {
        return;
    }
    const std::uint32_t silence = read_number(lame, silence_offset, silence_size);
    out.has_silence = true;
    out.delay = silence >> padding_bits;
    out.padding = silence & padding_mask;
}

EncoderHeader read_encoder_header(std::string_view frame,
                                  const RakitAudioMp3Header& header) noexcept {
    constexpr std::size_t vbri_offset = 32;
    constexpr std::size_t checksum_size = 2;
    EncoderHeader result;
    const std::size_t side_end = header.side_end;
    // An encoder can leave out the two bytes of the checksum when it places its
    // header: LAME does so.
    for (const std::size_t offset : {side_end, side_end - checksum_size}) {
        const std::string_view tag = frame.substr(std::min(offset, frame.size()));
        if (tag.starts_with("Xing") || tag.starts_with("Info")) {
            read_xing_header(tag, result);
            return result;
        }
    }
    for (const std::size_t offset : {vbri_offset, vbri_offset + checksum_size}) {
        result.found =
            result.found ||
            frame.substr(std::min(header_size + offset, frame.size())).starts_with("VBRI");
    }
    return result;
}

// Goes over the frames of a file, and leaves out the damaged ones. The work for
// the whole file is in proportion to its size.
class FrameWalk {
  public:
    FrameWalk(std::string_view bytes, std::size_t offset, const RakitAudioMp3Header& kind) noexcept
        : bytes_(bytes), next_(offset), kind_(kind) {}

    struct Frame {
        std::size_t offset = 0;
        RakitAudioMp3Header header{};
        // It comes right after the frame before it.
        bool follows = false;
    };

    // Gives false at the end of the file.
    [[nodiscard]] bool next(Frame& out) noexcept {
        for (;;) {
            if (!read_same_header(bytes_, next_, kind_, out.header)) {
                next_ = find_frame(next_);
                if (next_ == not_found) {
                    next_ = bytes_.size();
                    return false;
                }
                static_cast<void>(read_same_header(bytes_, next_, kind_, out.header));
            }
            const std::size_t start = next_;
            const std::size_t rest = bytes_.size() - start;
            const std::size_t end = start + out.header.size;
            if (out.header.size == rest || (out.header.size < rest && has_header(end))) {
                next_ = end;
            } else {
                // Bytes are missing in this frame, or other bytes follow it.
                next_ = std::min(find_frame(start + header_size), bytes_.size());
                if (out.header.size > rest || next_ < end) {
                    continue;
                }
            }
            out.offset = start;
            out.follows = start == last_end_;
            last_end_ = end;
            return true;
        }
    }

  private:
    [[nodiscard]] bool has_header(std::size_t offset) const noexcept {
        RakitAudioMp3Header header{};
        return read_same_header(bytes_, offset, kind_, header);
    }
    // The next frame from `offset` on that another header or the end of the file
    // follows.
    [[nodiscard]] std::size_t find_frame(std::size_t offset) const noexcept {
        for (std::size_t start = find_sync(bytes_, offset); start != not_found;
             start = find_sync(bytes_, start + 1)) {
            RakitAudioMp3Header header{};
            if (read_same_header(bytes_, start, kind_, header) &&
                (header.size == bytes_.size() - start || has_header(start + header.size))) {
                return start;
            }
        }
        return not_found;
    }

    std::string_view bytes_;
    std::size_t next_;
    std::size_t last_end_ = not_found;
    RakitAudioMp3Header kind_;
};

// The frames that a decoder needs before it gives the right samples: their
// sound goes on in the frame after them. A frame of MPEG 1 has two parts, and
// each part needs only the one before it.
constexpr std::size_t warm_up_frames(std::uint32_t packet_frames) noexcept {
    constexpr std::uint32_t long_frame = 1152;
    return packet_frames == long_frame ? 1 : 2;
}

// Finds where a decoder must start for each frame. A frame can use bytes of the
// frames before it (the bit reservoir).
class LeadFinder {
  public:
    explicit LeadFinder(std::size_t warm_up) noexcept : warm_up_(warm_up) {}

    // Takes the next frame. Gives false when it gives no sound: it is broken, or
    // the bytes that it needs are missing. `lead` gets the bytes from the frame
    // where a decoder starts.
    [[nodiscard]] bool add(std::string_view bytes, const FrameWalk::Frame& frame,
                           std::size_t& lead) noexcept {
        if (!frame.follows) {
            restart();
        }
        RakitAudioMp3Side side{};
        const auto size = static_cast<int>(frame.header.size);
        if (rakit_audio_mp3_read_side(unsigned_bytes(bytes, frame.offset), size, &side) == 0) {
            // A decoder forgets all frames before a broken one.
            restart();
            return false;
        }
        const std::size_t main_size = frame.header.size - frame.header.side_end;
        const bool sounds = side.bytes_before <= reservoir_;
        const std::size_t total =
            main_size + (sounds ? std::size_t{side.bytes_before} : reservoir_);
        const std::size_t used = sounds ? std::size_t{side.bytes_used} : 0;
        reservoir_ =
            std::min<std::size_t>(total - std::min(total, used), RAKIT_AUDIO_MP3_RESERVOIR_SIZE);
        at(count_) = Past{
            .offset = frame.offset,
            .main_before = main_bytes_,
            .bytes_before = sounds ? side.bytes_before : 0,
        };
        lead = frame.offset - at(find_start()).offset;
        main_bytes_ += main_size;
        ++count_;
        return sounds;
    }

  private:
    // A frame has at least 1 byte of main data, a frame of MPEG 2 needs at most
    // 255 bytes of the frames before it, and one of MPEG 1 has at least 58 of
    // the 511 bytes that it needs. So this has room for all frames of a start.
    static constexpr std::size_t history = 512;

    struct Past {
        std::size_t offset = 0;
        // The main data of the frames before it.
        std::uint64_t main_before = 0;
        std::size_t bytes_before = 0;
    };

    [[nodiscard]] Past& at(std::size_t index) noexcept { return std::span(past_)[index % history]; }

    void restart() noexcept {
        count_ = 0;
        main_bytes_ = 0;
        reservoir_ = 0;
    }

    // The frame where a decoder starts for the frame `count_`: it has all bytes
    // for this frame and for the ones that warm it up.
    [[nodiscard]] std::size_t find_start() noexcept {
        const std::size_t first = count_ - std::min(count_, warm_up_);
        const std::size_t oldest = count_ - std::min(count_, history - 1);
        std::size_t start = first;
        for (std::size_t index = first; index <= count_; ++index) {
            const Past& frame = at(index);
            while (start > oldest &&
                   frame.main_before - at(start).main_before < frame.bytes_before) {
                --start;
            }
        }
        return start;
    }

    std::size_t warm_up_;
    std::array<Past, history> past_{};
    // The frames since the last gap, and their main data.
    std::size_t count_ = 0;
    std::uint64_t main_bytes_ = 0;
    // The bytes that a decoder keeps for the next frame.
    std::size_t reservoir_ = 0;
};

std::size_t aligned_state_size() noexcept {
    return (rakit_audio_mp3_state_size() + memory_alignment - 1) / memory_alignment *
           memory_alignment;
}

} // namespace

bool is_mp3_file(std::string_view bytes) noexcept {
    if (bytes.starts_with("RIFF") || bytes.starts_with("OggS")) {
        return false;
    }
    Mp3Audio audio;
    return bytes.starts_with("ID3") || find_audio(bytes, audio);
}

bool starts_as_mp3(std::string_view bytes) noexcept {
    RakitAudioMp3Header first{};
    RakitAudioMp3Header second{};
    return bytes.starts_with("ID3") ||
           (read_header(bytes, 0, first) && read_same_header(bytes, first.size, first, second));
}

std::expected<Mp3File, Mp3Failure> Mp3File::open(std::string_view bytes,
                                                 const HostAllocator& allocator,
                                                 rkau_memory_tag tag) noexcept {
    const auto no_audio = [] noexcept {
        return std::unexpected(
            Mp3Failure{.error = Error::invalid_file, .message = no_audio_message});
    };
    Mp3Audio audio;
    if (!find_audio(bytes, audio)) {
        return no_audio();
    }
    const EncoderHeader encoder =
        read_encoder_header(audio.bytes.substr(audio.first, audio.header.size), audio.header);
    const std::size_t start = audio.first + (encoder.found ? audio.header.size : 0);
    Mp3File file;
    file.bytes_ = audio.bytes;
    file.packet_frames_ = audio.header.frame_count;
    file.channel_count_ = audio.header.channel_count;
    file.sample_rate_ = audio.header.sample_rate;
    const auto each_place = [&](const auto& use) noexcept {
        FrameWalk walk(audio.bytes, start, audio.header);
        LeadFinder leads(warm_up_frames(file.packet_frames_));
        FrameWalk::Frame frame;
        while (walk.next(frame)) {
            std::size_t lead = 0;
            if (leads.add(audio.bytes, frame, lead)) {
                // A lead is at most 9 frames of MPEG 1 or 257 small ones of MPEG
                // 2, which are about 10000 bytes.
                constexpr std::uint64_t offset_mask = (std::uint64_t{1} << 48U) - 1;
                constexpr std::uint64_t lead_mask = 0xFFFF;
                use(Place{.offset = frame.offset & offset_mask, .lead = lead & lead_mask});
            }
        }
    };
    // Two walks: the first one counts, so that the table gets memory of the
    // exact size once.
    std::size_t place_count = 0;
    each_place([&place_count](const Place&) noexcept { ++place_count; });
    if (place_count == 0) {
        return no_audio();
    }
    const std::expected<Place*, Error> places = allocator.allocate_array<Place>(place_count, tag);
    if (!places) {
        return std::unexpected(Mp3Failure{.error = places.error(), .message = {}});
    }
    file.allocator_ = allocator;
    file.tag_ = tag;
    file.places_ = *places;
    file.place_count_ = place_count;
    Place* next = *places;
    each_place([&next](const Place& place) noexcept { *next++ = place; });

    file.frame_count_ = std::uint64_t{place_count} * file.packet_frames_;
    if (encoder.has_silence) {
        // Each decoder adds this silence too, before the one of the encoder.
        constexpr std::uint64_t decoder_delay = 529;
        // The numbers are for the whole file: a file that lost its first or
        // its last frames has no silence there.
        const std::uint64_t before =
            file.places_[0].offset == start ? encoder.delay + decoder_delay : 0;
        const bool whole = encoder.frame_count == 0 || encoder.frame_count == place_count;
        const std::uint64_t after =
            whole ? encoder.padding - std::min<std::uint64_t>(encoder.padding, decoder_delay) : 0;
        // Silence that leaves no sound, or almost none, cannot be right. A loop
        // over a few frames would also decode the file many times in a block.
        constexpr std::uint64_t least_frames = 64;
        if (before + after + least_frames <= file.frame_count_) {
            file.first_frame_ = before;
            file.frame_count_ -= before + after;
        }
    }
    return file;
}

std::size_t Mp3Reader::memory_size() noexcept {
    return aligned_state_size() + (RAKIT_AUDIO_MP3_MAX_SAMPLES * sizeof(float));
}

void Mp3Reader::start(const Mp3File& file, std::span<std::byte> memory) noexcept {
    file_ = &file;
    state_ = memory.data();
    samples_ = reinterpret_cast<float*>(memory.data() + aligned_state_size());
    static_cast<void>(seek(0));
}

bool Mp3Reader::follows(std::size_t index) const noexcept {
    if (index == 0) {
        return false;
    }
    const std::size_t last = file_->places()[index - 1].offset;
    RakitAudioMp3Header header{};
    return read_header(file_->bytes_, last, header) &&
           last + header.size == file_->places()[index].offset;
}

void Mp3Reader::lead_in(std::size_t index) noexcept {
    rakit_audio_mp3_reset(state_);
    std::size_t first_warm = index;
    for (std::size_t count = warm_up_frames(file_->packet_frames_);
         count > 0 && follows(first_warm); --count) {
        --first_warm;
    }
    const Mp3File::Place& target = file_->places()[index];
    const std::size_t warm_offset = file_->places()[first_warm].offset;
    // The table has only whole frames that follow each other here.
    std::size_t offset = target.offset - target.lead;
    RakitAudioMp3Header header{};
    while (offset < target.offset && read_header(file_->bytes_, offset, header)) {
        const unsigned char* const frame = unsigned_bytes(file_->bytes_, offset);
        if (offset < warm_offset) {
            rakit_audio_mp3_feed(state_, frame, static_cast<int>(header.size));
        } else {
            static_cast<void>(
                rakit_audio_mp3_decode(state_, frame, static_cast<int>(header.size), samples_));
        }
        offset += header.size;
    }
}

Mp3Packet Mp3Reader::next() noexcept {
    const std::uint64_t packet_frames = file_->packet_frames_;
    const std::uint64_t first = index_ * packet_frames;
    const std::uint64_t end = file_->first_frame_ + file_->frame_count_;
    if (first >= end) {
        return {};
    }
    if (!decoded_before_ || !follows(index_)) {
        lead_in(index_);
    }
    const std::size_t offset = file_->places()[index_].offset;
    RakitAudioMp3Header header{};
    static_cast<void>(read_header(file_->bytes_, offset, header));
    const int decoded = rakit_audio_mp3_decode(state_, unsigned_bytes(file_->bytes_, offset),
                                               static_cast<int>(header.size), samples_);
    const std::uint32_t channels = file_->channel_count_;
    if (std::cmp_not_equal(decoded, file_->packet_frames_)) {
        // The load found that the frame gives sound, so this never happens. The
        // frames after it stay at their places if it ever does.
        std::fill_n(samples_, packet_frames * channels, 0.0F);
    }
    ++index_;
    decoded_before_ = true;
    // The sound starts and ends in the middle of a packet.
    const std::uint64_t skipped = std::max(file_->first_frame_, first) - first;
    return Mp3Packet{
        .samples = samples_ + (skipped * channels),
        .frame_count = static_cast<std::uint32_t>(std::min(packet_frames, end - first) - skipped),
    };
}

std::uint32_t Mp3Reader::seek(std::uint64_t frame) noexcept {
    decoded_before_ = false;
    if (frame >= file_->frame_count_) {
        index_ = file_->place_count_;
        return 0;
    }
    const std::uint64_t place = file_->first_frame_ + frame;
    index_ = static_cast<std::size_t>(place / file_->packet_frames_);
    return static_cast<std::uint32_t>(
        std::min<std::uint64_t>(place % file_->packet_frames_, frame));
}

std::expected<DecodedSound, Mp3Failure>
decode_mp3(std::string_view bytes, const HostAllocator& allocator, rkau_memory_tag tag) noexcept {
    const auto failure = [](Error error) noexcept {
        return std::unexpected(Mp3Failure{.error = error, .message = {}});
    };
    const std::expected<Mp3File, Mp3Failure> file =
        Mp3File::open(bytes, allocator, RKAU_MEMORY_TAG_TEMPORARY);
    if (!file) {
        return std::unexpected(file.error());
    }
    const std::uint32_t channels = file->channel_count();
    if (file->frame_count() > SIZE_MAX / channels) {
        return failure(Error::out_of_memory);
    }
    const auto frame_count = static_cast<std::size_t>(file->frame_count());
    if (frame_count == 0) {
        return DecodedSound(allocator, tag, nullptr, 0, channels, file->sample_rate());
    }
    const std::expected<float*, Error> samples =
        allocator.allocate_array<float>(frame_count * channels, tag);
    if (!samples) {
        return failure(samples.error());
    }
    DecodedSound sound(allocator, tag, *samples, frame_count, channels, file->sample_rate());
    const std::size_t memory_size = Mp3Reader::memory_size();
    const std::expected<void*, Error> memory =
        allocator.allocate_block(memory_size, memory_alignment, RKAU_MEMORY_TAG_TEMPORARY);
    if (!memory) {
        return failure(memory.error());
    }
    Mp3Reader reader;
    reader.start(*file, std::span(static_cast<std::byte*>(*memory), memory_size));
    std::size_t written = 0;
    for (Mp3Packet packet = reader.next(); packet.frame_count > 0; packet = reader.next()) {
        copy_safe_samples(packet.samples, std::size_t{packet.frame_count} * channels,
                          *samples + (written * channels));
        written += packet.frame_count;
    }
    allocator.deallocate_block(*memory, memory_size, memory_alignment, RKAU_MEMORY_TAG_TEMPORARY);
    return sound;
}

#else

// A build without the MP3 decoder: no file is an MP3 file, so nothing makes a
// reader.

bool is_mp3_file(std::string_view /*bytes*/) noexcept {
    return false;
}

bool starts_as_mp3(std::string_view /*bytes*/) noexcept {
    return false;
}

std::expected<Mp3File, Mp3Failure> Mp3File::open(std::string_view /*bytes*/,
                                                 const HostAllocator& /*allocator*/,
                                                 rkau_memory_tag /*tag*/) noexcept {
    return std::unexpected(Mp3Failure{});
}

std::size_t Mp3Reader::memory_size() noexcept {
    return 0;
}

void Mp3Reader::start(const Mp3File& file, std::span<std::byte> /*memory*/) noexcept {
    file_ = &file;
}

Mp3Packet Mp3Reader::next() noexcept {
    return {};
}

std::uint32_t Mp3Reader::seek(std::uint64_t /*frame*/) noexcept {
    return 0;
}

std::expected<DecodedSound, Mp3Failure> decode_mp3(std::string_view /*bytes*/,
                                                   const HostAllocator& /*allocator*/,
                                                   rkau_memory_tag /*tag*/) noexcept {
    return std::unexpected(Mp3Failure{});
}

#endif

} // namespace rakit::audio::codec
