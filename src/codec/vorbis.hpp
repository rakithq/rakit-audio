// The Ogg Vorbis decoder: the bytes of an Ogg Vorbis file in, float samples
// out. It uses stb_vorbis (docs/adr/0008-stb-vorbis-for-ogg-vorbis.md) in
// memory that the caller gives, so that it never allocates while it decodes.
#pragma once

#include "codec/vorbis_stb.h"
#include "codec/wav.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio::codec {

// Why a Vorbis file cannot be used: Error::out_of_memory, or
// Error::invalid_file with a message for the author of the file.
struct VorbisFailure {
    Error error = Error::invalid_file;
    std::string_view message;
    // The bytes end before the headers end: open again with more bytes.
    bool need_more_data = false;
};

// The result of one decode step.
struct VorbisPacket {
    // The bytes that the step used. 0 with no frames: the next packet is not
    // complete in the bytes, so the step needs more bytes.
    std::size_t bytes_used = 0;
    // The frames that the packet gives. Can be 0, for example for the first
    // packet of a stream.
    std::uint32_t frame_count = 0;
    // Only for skip(): how many of these frames come after the middle of the
    // packet. An Ogg page gives the middle of its last packet as its position,
    // so the decoder is so many frames after it. At most a quarter of the
    // largest block, max_early_frames.
    std::uint32_t early_frames = 0;
    // One array of frame_count samples for each channel, in memory of the
    // decoder. They stay valid until the next call of the decoder.
    const float* const* channels = nullptr;
};

constexpr std::uint32_t max_early_frames = 2048;

// The message of the failure for a file that needs more memory.
constexpr std::string_view vorbis_memory_message =
    "the sound needs more decoder memory than decoder_memory_size gives";

// The alignment of decoder work memory.
constexpr std::size_t vorbis_memory_alignment = 16;

// A unit of decoder work memory, with the alignment that open() needs.
struct alignas(vorbis_memory_alignment) VorbisMemoryUnit {
    std::array<std::byte, vorbis_memory_alignment> bytes;
};

// The memory units for work memory of at least `size` bytes.
[[nodiscard]] constexpr std::size_t vorbis_memory_units(std::size_t size) noexcept {
    return (size + sizeof(VorbisMemoryUnit) - 1) / sizeof(VorbisMemoryUnit);
}

// The smallest work memory that open() takes. A real file needs much more
// (about 200 KiB for a file from libvorbis); open() reports a file that does
// not fit.
constexpr std::size_t min_vorbis_memory_size = 4096;

// One Vorbis decoder in work memory of the caller. Copies share the same
// decoder; the work memory must stay valid while a copy uses it. It needs no
// close: the caller can use the memory again.
class VorbisDecoder {
  public:
    VorbisDecoder() noexcept = default;

    // Opens a decoder over the start of a file. `bytes` must hold all three
    // header packets of the file; when they do not, the failure has
    // need_more_data set. On success, header_size() gives the bytes of the
    // headers, and the first audio page starts there. Gives an invalid_file
    // failure when the bytes are not Ogg Vorbis, the file needs more memory
    // than `memory` has, or the file does not have 1 or 2 channels or a
    // sample rate from 1000 to 384000. `memory` must have an alignment of
    // 16 and at least min_vorbis_memory_size bytes.
    [[nodiscard]] static std::expected<VorbisDecoder, VorbisFailure>
    open(std::span<std::byte> memory, std::string_view bytes) noexcept;
    // The same with the inverse MDCT `mdct`, or with the plain one of stb_vorbis
    // for null.
    [[nodiscard]] static std::expected<VorbisDecoder, VorbisFailure>
    open(std::span<std::byte> memory, std::string_view bytes,
         const RakitAudioVorbisMdct* mdct) noexcept;

    // Decodes the next packet from `bytes`, which must start right after
    // the bytes that the steps before used. A broken packet gives no frames:
    // the decoder then looks for the next page in the bytes that follow.
    [[nodiscard]] VorbisPacket decode(std::string_view bytes) const noexcept;

    // Puts the decoder back to its state right after open(), so that it can
    // decode the audio again from header_size(), with the same frames.
    void restart() const noexcept;

    // Moves on over the next packet as decode() does, with the same result but
    // no channels: it decodes no audio, and the packet after it gives wrong
    // samples.
    [[nodiscard]] VorbisPacket skip(std::string_view bytes) const noexcept;

    // Makes the decoder ready for the start of any page that starts with a
    // packet, in place of header_size(). The first packet gives no frames.
    void start_at_page() const noexcept;

    // The bytes of the state of a decoder: its place in the file, without the
    // samples of the last packet that the next packet needs.
    [[nodiscard]] static std::size_t state_size() noexcept;
    // Copies the state to and from `state`, of state_size() bytes and with the
    // alignment of decoder work memory. After a restore, the first packet
    // gives wrong samples.
    void save(std::span<std::byte> state) const noexcept;
    void restore(std::span<const std::byte> state) const noexcept;

    [[nodiscard]] bool is_open() const noexcept { return handle_ != nullptr; }
    [[nodiscard]] std::uint32_t channel_count() const noexcept { return channel_count_; }
    [[nodiscard]] std::uint32_t sample_rate() const noexcept { return sample_rate_; }
    [[nodiscard]] std::size_t header_size() const noexcept { return header_size_; }
    // The state of stb_vorbis (codec/vorbis_stb.h), for the shared setups of
    // codec/vorbis_file.hpp.
    [[nodiscard]] void* state() const noexcept { return handle_; }

  private:
    void* handle_ = nullptr;
    // A copy of the decoder state right after open(), for restart().
    void* state_ = nullptr;
    std::uint32_t channel_count_ = 0;
    std::uint32_t sample_rate_ = 0;
    std::size_t header_size_ = 0;
};

// Decodes all frames of an Ogg Vorbis file into memory from `allocator`
// with `tag`, for the decoded load mode. `memory` is work memory for a
// decoder (see VorbisDecoder::open). A broken packet in the audio gives no
// frames, and the decode goes on after it. A sample that is not finite
// becomes 0, and one larger than 65536 becomes 65536.
[[nodiscard]] std::expected<DecodedSound, VorbisFailure>
decode_vorbis(std::string_view bytes, std::span<std::byte> memory, const HostAllocator& allocator,
              rkau_memory_tag tag) noexcept;

// True when `bytes` start like an Ogg file.
[[nodiscard]] bool is_ogg(std::string_view bytes) noexcept;

// True when `bytes` start like an Ogg file and the library has the Ogg
// Vorbis decoder (the build option RKAU_VORBIS, src/rkau_build_options.h).
// Without the decoder, an Ogg file is a file of no known format.
[[nodiscard]] bool is_vorbis_file(std::string_view bytes) noexcept;

} // namespace rakit::audio::codec
