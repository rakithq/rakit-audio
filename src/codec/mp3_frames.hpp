// The parts of an MP3 file: its tags, its frames and the header of its encoder,
// for the reader of a file in memory (mp3_file.hpp) and for a stream
// (mp3_stream.hpp). Only a build with the MP3 decoder has these functions.
#pragma once

#include "codec/mp3_dec.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace rakit::audio::codec {

constexpr std::size_t mp3_header_size = RAKIT_AUDIO_MP3_HEADER_SIZE;
constexpr std::size_t mp3_not_found = std::string_view::npos;

[[nodiscard]] inline const unsigned char* unsigned_bytes(std::string_view bytes,
                                                         std::size_t offset) noexcept {
    return reinterpret_cast<const unsigned char*>(bytes.data()) + offset;
}

// Reads the frame header at `offset`, when there is one.
[[nodiscard]] bool read_mp3_header(std::string_view bytes, std::size_t offset,
                                   RakitAudioMp3Header& out) noexcept;

// The bytes from the start of `bytes` to the end of the tag there, or 0 when
// there is none. `bytes` can have fewer bytes than the tag: mp3_tag_mark_size
// ones are enough.
constexpr std::size_t mp3_tag_mark_size = 32;
[[nodiscard]] std::uint64_t mp3_leading_tag_size(std::string_view bytes) noexcept;

// The bytes of the tag that ends at the end of `bytes`, or 0 when there is none.
// `bytes` can have fewer bytes than the tag: mp3_tag_end_size ones are enough.
constexpr std::size_t mp3_tag_end_size = 128;
[[nodiscard]] std::uint64_t mp3_trailing_tag_size(std::string_view bytes) noexcept;

// The first frame of the audio in `bytes` from `offset` on: two bytes of other
// data look like a header now and then, so more than one header in a row must
// fit. That is three, or two when the file ends after them. `last` tells that
// the file ends at the end of `bytes`; else a frame whose next headers are not
// in `bytes` does not count. Gives its offset, or mp3_not_found.
[[nodiscard]] std::size_t find_first_mp3_frame(std::string_view bytes, std::size_t offset,
                                               bool last, RakitAudioMp3Header& out) noexcept;
// The most bytes that find_first_mp3_frame() needs from the start of a frame.
constexpr std::size_t mp3_first_frame_bytes = 4500;

// What the header frame of an encoder tells. This frame has no sound.
constexpr std::size_t mp3_seek_places = 100;
struct Mp3EncoderHeader {
    bool found = false;
    // Each frame has the same bit rate (the name "Info").
    bool one_bit_rate = false;
    // The count of the frames after it, or 0 when it does not tell it, and the
    // bytes from its start to the end of the audio, or 0.
    std::uint32_t frame_count = 0;
    std::uint32_t byte_count = 0;
    // The place of each hundredth part of the sound, in parts of 256 of the
    // bytes.
    bool has_seek_table = false;
    std::array<std::uint8_t, mp3_seek_places> seek_table{};
    // The frames of silence that the encoder added at the start and at the end.
    bool has_silence = false;
    std::uint32_t delay = 0;
    std::uint32_t padding = 0;
};
[[nodiscard]] Mp3EncoderHeader read_mp3_encoder_header(std::string_view frame,
                                                       const RakitAudioMp3Header& header) noexcept;

// The silence to leave out at the two ends of `total` frames. `whole` tells that
// the file still has its last frame, and `has_start` the same for its first one.
// No silence when it leaves no sound, or almost none.
struct Mp3Silence {
    std::uint64_t before = 0;
    std::uint64_t after = 0;
};
[[nodiscard]] Mp3Silence mp3_silence(const Mp3EncoderHeader& encoder, std::uint64_t total,
                                     bool has_start, bool whole) noexcept;

// What the bytes at one place of a file are.
struct Mp3Step {
    enum class Kind : std::uint8_t {
        // A whole frame, of `size` bytes.
        frame,
        // `size` bytes with no whole frame: another part of the file, or a
        // damaged frame.
        junk,
        // Only more bytes tell it: up to mp3_step_bytes from this place.
        need_more,
    };
    Kind kind = Kind::need_more;
    std::size_t size = 0;
    RakitAudioMp3Header header{};
};
constexpr std::size_t mp3_largest_frame = 1441;
constexpr std::size_t mp3_step_bytes = (2 * mp3_largest_frame) + mp3_header_size;

// Tells what is at the start of `bytes`: the next frame of the sound with the
// frames of `kind`, or bytes to leave out. `last` tells that the audio ends at
// the end of `bytes`: there is always a step then, unless `bytes` is empty. The
// steps through a file are the same for each division of its bytes, and their
// work is in proportion to its size.
[[nodiscard]] Mp3Step next_mp3_step(std::string_view bytes, bool last,
                                    const RakitAudioMp3Header& kind) noexcept;

// The frames that a decoder needs before it gives the right samples: their
// sound goes on in the frame after them. A frame of MPEG 1 has two parts, and
// each part needs only the one before it.
[[nodiscard]] constexpr std::size_t mp3_warm_up_frames(std::uint32_t packet_frames) noexcept {
    constexpr std::uint32_t long_frame = 1152;
    return packet_frames == long_frame ? 1 : 2;
}

// The bytes of the frames before the next one that a decoder has for it (the
// bit reservoir).
class Mp3Reservoir {
  public:
    enum class Sound : std::uint8_t {
        // The frame decodes.
        yes,
        // Bytes that it needs are missing. The decoder keeps its bytes.
        missing,
        // It is broken. The decoder forgets all frames before it.
        broken,
    };
    // Takes the whole frame `frame`, which follows the last one.
    // `out_bytes_before` gets the bytes that it needs of the ones before it.
    [[nodiscard]] Sound add(std::string_view frame, const RakitAudioMp3Header& header,
                            std::size_t& out_bytes_before) noexcept;
    void restart() noexcept { bytes_ = 0; }

  private:
    std::size_t bytes_ = 0;
};

// Finds where a decoder must start for each frame.
class Mp3LeadFinder {
  public:
    explicit Mp3LeadFinder(std::size_t warm_up) noexcept : warm_up_(warm_up) {}

    // Takes the next frame, which starts at the byte `offset` of the file.
    // `follows` tells that it comes right after the one before. Gives false when
    // it gives no sound. `lead` gets the bytes from the frame where a decoder
    // starts.
    [[nodiscard]] bool add(std::string_view frame, const RakitAudioMp3Header& header,
                           std::uint64_t offset, bool follows, std::size_t& lead) noexcept;

  private:
    // A frame has at least 1 byte of main data, a frame of MPEG 2 needs at most
    // 255 bytes of the frames before it, and one of MPEG 1 has at least 58 of
    // the 511 bytes that it needs. So this has room for all frames of a start.
    static constexpr std::size_t history = 512;

    struct Past {
        std::uint64_t offset = 0;
        // The main data of the frames before it.
        std::uint64_t main_before = 0;
        std::size_t bytes_before = 0;
    };

    [[nodiscard]] Past& at(std::size_t index) noexcept { return std::span(past_)[index % history]; }
    void restart() noexcept;
    // The frame where a decoder starts for the frame `count_`: it has all bytes
    // for this frame and for the ones that warm it up. So it also has them for
    // the next frames: a decoder keeps no byte from before the ones that its
    // last frame needs.
    [[nodiscard]] std::size_t find_start() noexcept;

    std::size_t warm_up_;
    std::array<Past, history> past_{};
    // The frames since the last gap, and their main data.
    std::size_t count_ = 0;
    std::uint64_t main_bytes_ = 0;
    Mp3Reservoir reservoir_;
};

// The place of an MP3 frame that gives sound, in 8 bytes: its byte in the file,
// and the bytes from the frame where a decoder must start for it.
struct Mp3Place {
    std::uint64_t offset : 48 = 0;
    std::uint64_t lead : 16 = 0;

    // A lead is at most 9 frames of MPEG 1 or 257 small ones of MPEG 2, which are
    // about 10000 bytes.
    [[nodiscard]] static constexpr Mp3Place make(std::uint64_t offset,
                                                 std::uint64_t lead) noexcept {
        constexpr std::uint64_t offset_mask = (std::uint64_t{1} << 48U) - 1;
        constexpr std::uint64_t lead_mask = 0xFFFF;
        Mp3Place place;
        place.offset = offset & offset_mask;
        place.lead = lead & lead_mask;
        return place;
    }
};

} // namespace rakit::audio::codec
