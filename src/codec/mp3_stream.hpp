// An MP3 file that comes in parts (docs/adr/0030-mp3-streams.md): where its
// audio starts, and a decoder and a counter that take its frames in order from
// the bytes that follow. None of them needs the size of the file. Always
// nothing in a build without the MP3 decoder.
#pragma once

#include "codec/mp3_dec.h"
#include "codec/mp3_frames.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace rakit::audio::codec {

// Where the audio starts in some bytes of a file.
struct Mp3Start {
    // The first frame, and the first one after the header frame of an encoder.
    std::size_t first = 0;
    std::size_t audio = 0;
    // The header of the frame at `audio`.
    RakitAudioMp3Header header{};
    Mp3EncoderHeader encoder;
    // The frame at `audio` gives sound: the file did not lose its start.
    bool sounds = false;
    // The mean size of the frames in the bytes from `audio` on, and the count of
    // the ones that give sound. All frames there have the same bit rate.
    double mean_size = 0.0;
    std::uint64_t packet_count = 0;
    bool one_bit_rate = false;

    // The byte count of the encoder fits audio that ends at the byte `end`. It
    // counts the header frame or not. A file that was cut, or that got other
    // bytes at its end, has another size.
    [[nodiscard]] bool fits_end(std::uint64_t end) const noexcept {
        const std::uint32_t size = encoder.byte_count;
        return size > 0 && (first + size == end || audio + size == end);
    }
};
// The start of the audio in `bytes` from `offset` on. `last` tells that the
// audio ends at the end of `bytes`; else the start must have
// mp3_first_frame_bytes there.
[[nodiscard]] std::optional<Mp3Start> find_mp3_start(std::string_view bytes, std::size_t offset,
                                                     bool last) noexcept;

// The first frame in `bytes` of the sound with the frames of `kind`, or
// mp3_not_found: see find_first_mp3_frame().
[[nodiscard]] std::size_t find_mp3_frame(std::string_view bytes, bool last,
                                         const RakitAudioMp3Header& kind) noexcept;

// The size of the tag at the start of a file or before its audio, and of the tag
// at the end of its bytes: see mp3_leading_tag_size() and
// mp3_trailing_tag_size().
[[nodiscard]] std::uint64_t mp3_tag_before(std::string_view bytes) noexcept;
[[nodiscard]] std::uint64_t mp3_tag_after(std::string_view bytes) noexcept;

// What Mp3StreamDecoder::next() found.
struct Mp3StreamPacket {
    // 0 when the decoder needs more bytes, up to mp3_step_bytes.
    std::size_t bytes_used = 0;
    // The bytes are no frame: the frame after them does not follow the last one.
    bool junk = false;
    // The samples, interleaved, as the decoder gives them (see safe_sample()).
    // None for junk and for a damaged frame.
    const float* samples = nullptr;
    std::uint32_t frame_count = 0;
    std::uint32_t bits_per_second = 0;
};

// Decodes the frames of a stream in order, in memory of the caller. The samples
// are the ones of the same file in memory (Mp3Reader), also after damage. Copies
// share the same decoder.
class Mp3StreamDecoder {
  public:
    // The memory of a decoder, and of a copy of its state.
    [[nodiscard]] static std::size_t memory_size() noexcept;
    [[nodiscard]] static std::size_t state_size() noexcept;

    // Gets ready for the first frame of a sound with the frames of `kind`.
    // `memory` must have an alignment of 16 and memory_size() bytes.
    void start(std::span<std::byte> memory, const RakitAudioMp3Header& kind) noexcept;

    // Decodes the next frame, or moves on over junk. `bytes` starts right after
    // the bytes of the steps before, and `last` tells that the audio ends at its
    // end. The samples stay valid until the next call.
    [[nodiscard]] Mp3StreamPacket next(std::string_view bytes, bool last) const noexcept;
    // The same with no decode: the samples are null, and the frames right after
    // it give wrong samples.
    [[nodiscard]] Mp3StreamPacket skip(std::string_view bytes, bool last) const noexcept;

    // What skip() gives, but the decoder does not move on.
    [[nodiscard]] Mp3StreamPacket peek(std::string_view bytes, bool last) const noexcept;

    // Forgets all frames before the next one.
    void restart() const noexcept;
    // Copies the state to and from `state`, of state_size() bytes.
    void save(std::span<std::byte> state) const noexcept;
    void restore(std::span<const std::byte> state) const noexcept;

  private:
    enum class Mode : std::uint8_t { decode, skip, peek };
    [[nodiscard]] Mp3StreamPacket step(std::string_view bytes, bool last, Mode mode) const noexcept;

    std::byte* state_ = nullptr;
    float* samples_ = nullptr;
    RakitAudioMp3Header kind_{};
};

// Counts the frames of a stream that give sound, with no decode.
class Mp3PacketCounter {
  public:
    // The memory of a counter.
    [[nodiscard]] static std::size_t memory_size() noexcept;
    // As Mp3StreamDecoder::start().
    void start(std::span<std::byte> memory, const RakitAudioMp3Header& kind) noexcept;

    struct Step {
        // 0 when the counter needs more bytes, up to mp3_step_bytes.
        std::size_t bytes_used = 0;
        // A frame that gives sound, and the bytes from the frame where a decoder
        // must start for it and for each frame after it.
        bool sounds = false;
        std::size_t lead = 0;
    };
    // Moves on over the next frame or over junk, at the byte `offset` of the
    // file.
    [[nodiscard]] Step next(std::string_view bytes, bool last, std::uint64_t offset) noexcept;

  private:
    Mp3LeadFinder* leads_ = nullptr;
    RakitAudioMp3Header kind_{};
    bool follows_ = false;
};

// See mp3_silence().
[[nodiscard]] Mp3Silence mp3_stream_silence(const Mp3Start& start, std::uint64_t total,
                                            bool whole) noexcept;

} // namespace rakit::audio::codec
