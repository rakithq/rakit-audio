// A Vorbis file in memory that many voices play at the same time. The setup
// tables of a Vorbis decoder are large (about 150 KiB for a file from
// libvorbis), and all files with the same encoder settings have the same
// ones. So the tables are in a VorbisSetup that the files share, and a voice
// needs only a small VorbisReader: with a copy of the tables for each voice,
// the tables of many voices do not fit in the cache of the processor.
#pragma once

#include "codec/vorbis.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio::codec {

// The memory of a reader slot that takes the files of a context with
// `decoder_memory_size` bytes for a decoder with tables of its own. A reader
// needs about 30 KiB for a file from libvorbis; 128 KiB is enough for the
// largest blocks of Vorbis, and more work memory makes room for more.
[[nodiscard]] constexpr std::size_t
vorbis_reader_slot_size(std::size_t decoder_memory_size) noexcept {
    constexpr std::size_t usual_size = std::size_t{128} * 1024;
    return std::max(std::min(decoder_memory_size, usual_size), decoder_memory_size / 2);
}

// The setup tables for the files with the same encoder settings: the same
// identification header and setup header. They do not change after make().
class VorbisSetup {
  public:
    VorbisSetup() noexcept = default;
    ~VorbisSetup();
    VorbisSetup(VorbisSetup&& other) noexcept;
    VorbisSetup& operator=(VorbisSetup&& other) noexcept;
    VorbisSetup(const VorbisSetup&) = delete;
    VorbisSetup& operator=(const VorbisSetup&) = delete;

    // Makes the tables for the Vorbis file `bytes`, in `memory_size` bytes
    // of work memory from `allocator`. Gives the failures of
    // VorbisDecoder::open() and Error::out_of_memory.
    [[nodiscard]] static std::expected<VorbisSetup, VorbisFailure>
    make(std::string_view bytes, std::size_t memory_size, const HostAllocator& allocator,
         rkau_memory_tag tag) noexcept;

    // True when the file `bytes` has the headers that the tables are for.
    [[nodiscard]] bool fits(std::string_view bytes) const noexcept;

    // The decoder that has the tables (codec/vorbis_stb.h).
    [[nodiscard]] const void* state() const noexcept { return state_; }

  private:
    HostAllocator allocator_{rkau_allocator{}};
    rkau_memory_tag tag_ = 0;
    // The work memory of the decoder, then the two headers.
    VorbisMemoryUnit* memory_ = nullptr;
    std::size_t unit_count_ = 0;
    const void* state_ = nullptr;
    std::string_view headers_;
};

// A Vorbis file in memory, ready for readers. `bytes` and the setup must
// stay valid while it exists.
class VorbisFile {
  public:
    VorbisFile() noexcept = default;
    ~VorbisFile();
    VorbisFile(VorbisFile&& other) noexcept;
    VorbisFile& operator=(VorbisFile&& other) noexcept;
    VorbisFile(const VorbisFile&) = delete;
    VorbisFile& operator=(const VorbisFile&) = delete;

    // Opens the file `bytes` with the tables of `setup`, which must fit it.
    // It walks over the packets of the file, and decodes no audio, to count
    // its frames and to find the places where a seek can start. `work` is
    // work memory for a decoder (see VorbisDecoder::open). Gives the
    // failures of VorbisDecoder::open() and Error::out_of_memory.
    [[nodiscard]] static std::expected<VorbisFile, VorbisFailure>
    open(std::string_view bytes, const VorbisSetup& setup, std::span<std::byte> work,
         const HostAllocator& allocator, rkau_memory_tag tag) noexcept;

    [[nodiscard]] std::uint32_t channel_count() const noexcept { return channel_count_; }
    [[nodiscard]] std::uint32_t sample_rate() const noexcept { return sample_rate_; }
    // The frames that a decode of the whole file gives.
    [[nodiscard]] std::uint64_t frame_count() const noexcept { return frame_count_; }
    // The memory that a reader of the file needs.
    [[nodiscard]] std::size_t reader_memory_size() const noexcept { return reader_memory_size_; }

  private:
    friend class VorbisReader;

    // A page that starts with a new packet.
    struct SeekPoint {
        std::size_t offset = 0;
        // The frame after the frames of the first packet of the page. A
        // packet overlaps with the one before it, so a decode that starts
        // at the page gives the right samples from here on.
        std::uint64_t frame = 0;
        std::int64_t sample = 0;
        std::int32_t previous_length = 0;
    };

    [[nodiscard]] std::span<const SeekPoint> points() const noexcept;

    HostAllocator allocator_{rkau_allocator{}};
    rkau_memory_tag tag_ = 0;
    // The state of a decoder before the first audio packet, then the seek
    // points.
    VorbisMemoryUnit* memory_ = nullptr;
    std::size_t unit_count_ = 0;
    std::size_t point_count_ = 0;
    std::string_view bytes_;
    std::size_t header_size_ = 0;
    std::uint64_t frame_count_ = 0;
    std::size_t reader_memory_size_ = 0;
    std::uint32_t channel_count_ = 0;
    std::uint32_t sample_rate_ = 0;
};

// Decodes a VorbisFile for one voice, in memory of the caller. It never
// allocates, and a start or a seek costs only a few packets.
class VorbisReader {
  public:
    // Goes to the first frame of `file`. `memory` must have an alignment of
    // 16 and at least reader_memory_size() bytes; it and the file must stay
    // valid while the reader uses them.
    void start(const VorbisFile& file, std::span<std::byte> memory) noexcept;

    // Decodes the next packet. A packet with no bytes is the end of the
    // file. The samples stay valid until the next call.
    [[nodiscard]] VorbisPacket next() noexcept;

    // Goes to the packet that has the frame `frame`, and gives the frames of
    // that packet that come before it. At the end of the file, next() gives
    // no packet.
    std::uint32_t seek(std::uint64_t frame) noexcept;

    // The file of the last start().
    [[nodiscard]] const VorbisFile& file() const noexcept { return *file_; }

  private:
    // Moves on over the next packet, and gives its frames. Gives false at
    // the end of the file.
    [[nodiscard]] bool skip(std::uint64_t& frames) noexcept;
    // Goes to `point`, or to the start of the file for null.
    void go_to(const VorbisFile::SeekPoint* point) noexcept;

    const VorbisFile* file_ = nullptr;
    void* state_ = nullptr;
    void* buffers_ = nullptr;
    std::size_t offset_ = 0;
};

} // namespace rakit::audio::codec
