// An MP3 file in memory that many voices play at the same time
// (docs/adr/0028-minimp3-for-mp3.md). An MP3 frame does not tell its place in
// the sound, and it needs bytes and sound of the frames before it. So the load
// reads the headers of all frames once and keeps a small table of their places:
// a voice then starts at each frame of the sound, and the samples are the ones
// of a play from the start.
#pragma once

#include "codec/wav.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio::codec {

// True for a file with MP3 audio, and for one that starts with an ID3 tag.
// Always false in a build without the MP3 decoder. Only the content tells it,
// so ask for the formats with a clear mark at their start first.
[[nodiscard]] bool is_mp3_file(std::string_view bytes) noexcept;

// The same for `bytes` that can be only the start of a file: the first 4096
// bytes are enough for a file whose audio starts at its first byte.
[[nodiscard]] bool starts_as_mp3(std::string_view bytes) noexcept;

// Why a load failed: Error::out_of_memory, or Error::invalid_file with a
// message for the author of the file.
struct Mp3Failure {
    Error error = Error::invalid_file;
    std::string_view message;
};

// An MP3 file in memory, ready for readers. `bytes` must stay valid while it
// exists.
//
// The frames of the sound start at the first sample of the source and end at
// its last one when the file tells the silence that its encoder added (the
// LAME part of a Xing or Info header). Else they are all samples of the file.
class Mp3File {
  public:
    Mp3File() noexcept = default;
    ~Mp3File();
    Mp3File(Mp3File&& other) noexcept;
    Mp3File& operator=(Mp3File&& other) noexcept;
    Mp3File(const Mp3File&) = delete;
    Mp3File& operator=(const Mp3File&) = delete;

    // Finds the frames of the file `bytes`. It decodes no audio. A damaged part
    // is left out. The table gets memory from `allocator` with `tag`.
    [[nodiscard]] static std::expected<Mp3File, Mp3Failure>
    open(std::string_view bytes, const HostAllocator& allocator, rkau_memory_tag tag) noexcept;

    [[nodiscard]] std::uint32_t channel_count() const noexcept { return channel_count_; }
    [[nodiscard]] std::uint32_t sample_rate() const noexcept { return sample_rate_; }
    // The frames of the sound.
    [[nodiscard]] std::uint64_t frame_count() const noexcept { return frame_count_; }

  private:
    friend class Mp3Reader;

    // The place of one MP3 frame that gives sound: its offset in the file, and
    // the bytes from the frame where a decoder must start for it.
    struct Place {
        std::uint64_t offset : 48 = 0;
        std::uint64_t lead : 16 = 0;
    };

    [[nodiscard]] std::span<const Place> places() const noexcept { return {places_, place_count_}; }

    HostAllocator allocator_{rkau_allocator{}};
    rkau_memory_tag tag_ = 0;
    Place* places_ = nullptr;
    std::size_t place_count_ = 0;
    std::string_view bytes_;
    // The samples of one channel in an MP3 frame.
    std::uint32_t packet_frames_ = 0;
    // The frame of the first MP3 frame where the sound starts.
    std::uint64_t first_frame_ = 0;
    std::uint64_t frame_count_ = 0;
    std::uint32_t channel_count_ = 0;
    std::uint32_t sample_rate_ = 0;
};

// The samples of one MP3 frame, interleaved. No frames are the end of the file.
struct Mp3Packet {
    const float* samples = nullptr;
    std::uint32_t frame_count = 0;
};

// Decodes an Mp3File for one voice, in memory of the caller. It never
// allocates, and a start or a seek costs only a few MP3 frames.
class Mp3Reader {
  public:
    // The memory of a reader, for each file.
    [[nodiscard]] static std::size_t memory_size() noexcept;

    // Goes to the first frame of `file`. `memory` must have an alignment of 16
    // and at least memory_size() bytes; it and the file must stay valid while
    // the reader uses them.
    void start(const Mp3File& file, std::span<std::byte> memory) noexcept;

    // Decodes the next MP3 frame. The samples stay valid until the next call.
    // They are as the decoder gives them (see safe_sample()).
    [[nodiscard]] Mp3Packet next() noexcept;

    // Goes to the MP3 frame that has the frame `frame` of the sound, and gives
    // the frames of its packet that come before it. At the end of the file,
    // next() gives no packet.
    std::uint32_t seek(std::uint64_t frame) noexcept;

  private:
    // True when the MP3 frame `index` comes right after the one before it in
    // the table, so that a decoder can go on.
    [[nodiscard]] bool follows(std::size_t index) const noexcept;
    // Gets the decoder ready for the MP3 frame `index` from the ones before it.
    void lead_in(std::size_t index) noexcept;

    const Mp3File* file_ = nullptr;
    void* state_ = nullptr;
    float* samples_ = nullptr;
    // The MP3 frame that comes next, and whether the decoder is ready for it
    // when it follows the last one.
    std::size_t index_ = 0;
    bool decoded_before_ = false;
};

// Decodes the whole MP3 file `bytes`. The samples get memory from `allocator`
// with `tag`, and the decoder gets temporary memory from it.
[[nodiscard]] std::expected<DecodedSound, Mp3Failure>
decode_mp3(std::string_view bytes, const HostAllocator& allocator, rkau_memory_tag tag) noexcept;

} // namespace rakit::audio::codec
