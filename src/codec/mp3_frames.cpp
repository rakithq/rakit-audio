#include "codec/mp3_frames.hpp"

#include "rkau_build_options.h"

#include "codec/mp3_dec.h"
#include "codec/riff.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#if RKAU_MP3

namespace rakit::audio::codec {

namespace {

std::uint32_t byte_at(std::string_view bytes, std::size_t offset) noexcept {
    return static_cast<unsigned char>(bytes[offset]);
}

// read_mp3_header() for a frame that can be in one sound with the frames of
// `kind`. The bit rate and the stereo mode can change from frame to frame.
bool read_same_header(std::string_view bytes, std::size_t offset, const RakitAudioMp3Header& kind,
                      RakitAudioMp3Header& out) noexcept {
    // Each version of MPEG has its own sample rates.
    return read_mp3_header(bytes, offset, out) && out.sample_rate == kind.sample_rate &&
           out.channel_count == kind.channel_count;
}

// The offset of the next byte from `offset` on that can start a header.
std::size_t find_sync(std::string_view bytes, std::size_t offset) noexcept {
    return bytes.find('\xFF', offset);
}

// The size of an ID3v2 tag at the start of `bytes`, or 0.
std::uint64_t id3v2_size(std::string_view bytes) noexcept {
    constexpr std::size_t tag_header_size = 10;
    constexpr std::size_t flags_offset = 5;
    constexpr std::size_t size_offset = 6;
    constexpr std::uint32_t footer_flag = 0x10;
    if (bytes.size() < tag_header_size || !bytes.starts_with("ID3")) {
        return 0;
    }
    // Each byte of the size has 7 bits.
    std::uint64_t size = 0;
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
    return size;
}

// The size of an APE tag whose header or footer is at the start of `mark`,
// without the header, or 0.
constexpr std::size_t ape_mark_size = 32;
std::uint64_t ape_size(std::string_view mark) noexcept {
    constexpr std::size_t size_offset = 12;
    if (mark.size() < ape_mark_size || !mark.starts_with("APETAGEX")) {
        return 0;
    }
    return read_u32(mark, size_offset);
}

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
void read_xing_header(std::string_view tag, Mp3EncoderHeader& out) noexcept {
    constexpr std::size_t number_size = 4;
    constexpr std::size_t flags_offset = 4;
    constexpr std::uint32_t has_frames = 1;
    constexpr std::uint32_t has_bytes = 2;
    constexpr std::uint32_t has_table = 4;
    // The sizes of the fields in the order of their flags.
    constexpr std::array<std::size_t, 4> field_sizes{
        number_size,
        number_size,
        mp3_seek_places,
        number_size,
    };
    out.found = true;
    out.one_bit_rate = tag.starts_with("Info");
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
            } else if (flag == has_bytes) {
                out.byte_count = read_number(tag, offset, number_size);
            } else if (flag == has_table) {
                out.has_seek_table = true;
                std::ranges::copy(tag.substr(offset, size), out.seek_table.begin());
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

// Where a search in some bytes ended.
struct Found {
    enum class Kind : std::uint8_t { frame, nothing, unknown };
    Kind kind = Kind::nothing;
    // The frame, or the place where only more bytes tell if there is one.
    std::size_t offset = 0;
};

// Whether another header or the end of the audio is at `end`.
enum class Fit : std::uint8_t { yes, no, unknown };
Fit fits(std::string_view bytes, bool last, std::size_t end,
         const RakitAudioMp3Header& kind) noexcept {
    if (last && end == bytes.size()) {
        return Fit::yes;
    }
    if (end + mp3_header_size > bytes.size()) {
        return last ? Fit::no : Fit::unknown;
    }
    RakitAudioMp3Header header{};
    return read_same_header(bytes, end, kind, header) ? Fit::yes : Fit::no;
}

// The next frame that starts from `offset` to before `end`, and that another
// header or the end of the audio follows.
Found find_frame(std::string_view bytes, bool last, std::size_t offset, std::size_t end,
                 const RakitAudioMp3Header& kind) noexcept {
    for (std::size_t start = find_sync(bytes, offset); start < end;
         start = find_sync(bytes, start + 1)) {
        if (bytes.size() - start < mp3_header_size) {
            if (last) {
                break;
            }
            return {.kind = Found::Kind::unknown, .offset = start};
        }
        RakitAudioMp3Header header{};
        if (!read_same_header(bytes, start, kind, header)) {
            continue;
        }
        const Fit fit = fits(bytes, last, start + header.size, kind);
        if (fit != Fit::no) {
            return {
                .kind = fit == Fit::yes ? Found::Kind::frame : Found::Kind::unknown,
                .offset = start,
            };
        }
    }
    return {};
}

Mp3Step junk(std::size_t size) noexcept {
    return Mp3Step{.kind = Mp3Step::Kind::junk, .size = size, .header = {}};
}

} // namespace

bool read_mp3_header(std::string_view bytes, std::size_t offset,
                     RakitAudioMp3Header& out) noexcept {
    return offset <= bytes.size() && bytes.size() - offset >= mp3_header_size &&
           rakit_audio_mp3_read_header(unsigned_bytes(bytes, offset), &out) != 0;
}

std::uint64_t mp3_leading_tag_size(std::string_view bytes) noexcept {
    const std::uint64_t ape = ape_size(bytes);
    return ape > 0 ? ape_mark_size + ape : id3v2_size(bytes);
}

std::uint64_t mp3_trailing_tag_size(std::string_view bytes) noexcept {
    constexpr std::size_t id3v1_size = 128;
    constexpr std::size_t flags_offset = 20;
    constexpr std::uint32_t has_header = 0x80000000U;
    if (bytes.size() >= id3v1_size && bytes.substr(bytes.size() - id3v1_size).starts_with("TAG")) {
        return id3v1_size;
    }
    if (bytes.size() < ape_mark_size) {
        return 0;
    }
    const std::string_view footer = bytes.substr(bytes.size() - ape_mark_size);
    const std::uint64_t size = ape_size(footer);
    const bool header = size > 0 && (read_u32(footer, flags_offset) & has_header) != 0;
    return size + (header ? ape_mark_size : 0);
}

std::size_t find_first_mp3_frame(std::string_view bytes, std::size_t offset, bool last,
                                 RakitAudioMp3Header& out) noexcept {
    RakitAudioMp3Header first{};
    for (std::size_t start = find_sync(bytes, offset); start != mp3_not_found;
         start = find_sync(bytes, start + 1)) {
        RakitAudioMp3Header second{};
        RakitAudioMp3Header third{};
        if (!read_mp3_header(bytes, start, first) ||
            !read_same_header(bytes, start + first.size, first, second)) {
            continue;
        }
        const std::size_t end = start + first.size + second.size;
        if ((last && end == bytes.size()) || read_same_header(bytes, end, first, third)) {
            out = first;
            return start;
        }
    }
    return mp3_not_found;
}

Mp3EncoderHeader read_mp3_encoder_header(std::string_view frame,
                                         const RakitAudioMp3Header& header) noexcept {
    constexpr std::size_t vbri_offset = 32;
    constexpr std::size_t checksum_size = 2;
    Mp3EncoderHeader result;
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
            frame.substr(std::min(mp3_header_size + offset, frame.size())).starts_with("VBRI");
    }
    return result;
}

Mp3Silence mp3_silence(const Mp3EncoderHeader& encoder, std::uint64_t total, bool has_start,
                       bool whole) noexcept {
    if (!encoder.has_silence) {
        return {};
    }
    // Each decoder adds this silence too, before the one of the encoder.
    constexpr std::uint64_t decoder_delay = 529;
    const std::uint64_t before = has_start ? encoder.delay + decoder_delay : 0;
    const std::uint64_t after =
        whole ? encoder.padding - std::min<std::uint64_t>(encoder.padding, decoder_delay) : 0;
    // A loop over a few frames would also decode the file many times in a block.
    constexpr std::uint64_t least_frames = 64;
    if (before + after + least_frames > total) {
        return {};
    }
    return {.before = before, .after = after};
}

Mp3Step next_mp3_step(std::string_view bytes, bool last, const RakitAudioMp3Header& kind) noexcept {
    if (bytes.size() < mp3_header_size) {
        return last && !bytes.empty() ? junk(bytes.size()) : Mp3Step();
    }
    Mp3Step step{.kind = Mp3Step::Kind::frame, .size = 0, .header = {}};
    if (!read_same_header(bytes, 0, kind, step.header)) {
        const Found next = find_frame(bytes, last, 1, bytes.size(), kind);
        return junk(next.kind == Found::Kind::nothing ? bytes.size() : next.offset);
    }
    step.size = step.header.size;
    switch (fits(bytes, last, step.size, kind)) {
    case Fit::yes:
        return step;
    case Fit::unknown:
        return {};
    case Fit::no:
        break;
    }
    // Bytes are missing in this frame, or other bytes follow it. It is damaged
    // when another frame starts in it.
    const Found inside =
        find_frame(bytes, last, mp3_header_size, std::min(step.size, bytes.size()), kind);
    switch (inside.kind) {
    case Found::Kind::frame:
        return junk(inside.offset);
    case Found::Kind::unknown:
        return {};
    case Found::Kind::nothing:
        break;
    }
    return step.size > bytes.size() ? junk(bytes.size()) : step;
}

Mp3Reservoir::Sound Mp3Reservoir::add(std::string_view frame, const RakitAudioMp3Header& header,
                                      std::size_t& out_bytes_before) noexcept {
    out_bytes_before = 0;
    RakitAudioMp3Side side{};
    if (rakit_audio_mp3_read_side(unsigned_bytes(frame, 0), static_cast<int>(header.size), &side) ==
        0) {
        restart();
        return Sound::broken;
    }
    const std::size_t main_size = header.size - header.side_end;
    const bool sounds = side.bytes_before <= bytes_;
    const std::size_t total = main_size + (sounds ? std::size_t{side.bytes_before} : bytes_);
    const std::size_t used = sounds ? std::size_t{side.bytes_used} : 0;
    bytes_ = std::min<std::size_t>(total - std::min(total, used), RAKIT_AUDIO_MP3_RESERVOIR_SIZE);
    out_bytes_before = sounds ? side.bytes_before : 0;
    return sounds ? Sound::yes : Sound::missing;
}

bool Mp3LeadFinder::add(std::string_view frame, const RakitAudioMp3Header& header,
                        std::uint64_t offset, bool follows, std::size_t& lead) noexcept {
    if (!follows) {
        restart();
    }
    std::size_t bytes_before = 0;
    const Mp3Reservoir::Sound sound = reservoir_.add(frame, header, bytes_before);
    if (sound == Mp3Reservoir::Sound::broken) {
        restart();
        return false;
    }
    at(count_) = Past{
        .offset = offset,
        .main_before = main_bytes_,
        .bytes_before = bytes_before,
    };
    lead = static_cast<std::size_t>(offset - at(find_start()).offset);
    main_bytes_ += header.size - header.side_end;
    ++count_;
    return sound == Mp3Reservoir::Sound::yes;
}

void Mp3LeadFinder::restart() noexcept {
    count_ = 0;
    main_bytes_ = 0;
    reservoir_.restart();
}

std::size_t Mp3LeadFinder::find_start() noexcept {
    const std::size_t first = count_ - std::min(count_, warm_up_);
    const std::size_t oldest = count_ - std::min(count_, history - 1);
    std::size_t start = first;
    for (std::size_t index = first; index <= count_; ++index) {
        const Past& frame = at(index);
        while (start > oldest && frame.main_before - at(start).main_before < frame.bytes_before) {
            --start;
        }
    }
    return start;
}

} // namespace rakit::audio::codec

#endif
