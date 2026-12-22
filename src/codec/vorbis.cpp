#include "rkau_build_options.h"

#include "codec/vorbis.hpp"

#include "codec/mdct.hpp"
#include "codec/vorbis_stb.h"
#include "codec/wav.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <span>
#include <string_view>

namespace rakit::audio::codec {
namespace {

// The error codes of stb_vorbis (enum STBVorbisError) that open() tells
// apart.
constexpr int stb_need_more_data = 1;
constexpr int stb_out_of_memory = 3;
constexpr int stb_feature_not_supported = 4;
constexpr int stb_too_many_channels = 5;

constexpr std::size_t memory_alignment = vorbis_memory_alignment;

std::unexpected<VorbisFailure> invalid(std::string_view message) noexcept {
    return std::unexpected(VorbisFailure{.error = Error::invalid_file, .message = message});
}

// At most the largest int, the size type of stb_vorbis. A packet is much
// smaller, so a decode never needs more.
int clamp_size(std::size_t size) noexcept {
    constexpr auto largest = static_cast<std::size_t>(std::numeric_limits<int>::max());
    return static_cast<int>(std::min(size, largest));
}

const unsigned char* unsigned_bytes(std::string_view bytes) noexcept {
    return reinterpret_cast<const unsigned char*>(bytes.data());
}

} // namespace

std::expected<VorbisDecoder, VorbisFailure> VorbisDecoder::open(std::span<std::byte> memory,
                                                                std::string_view bytes) noexcept {
    return open(memory, bytes, best_mdct());
}

std::expected<VorbisDecoder, VorbisFailure>
VorbisDecoder::open(std::span<std::byte> memory, std::string_view bytes,
                    const RakitAudioVorbisMdct* mdct) noexcept {
    // The copy of the state for restart() comes first, then the work memory
    // of stb_vorbis.
    const std::size_t state_size = VorbisDecoder::state_size();
    if (memory.size() < min_vorbis_memory_size || memory.size() < state_size + memory_alignment) {
        return invalid(vorbis_memory_message);
    }
    // stb_vorbis uses a size in multiples of 8 bytes.
    constexpr unsigned size_mask = ~7U;
    const auto work_size =
        static_cast<int>(static_cast<unsigned>(clamp_size(memory.size() - state_size)) & size_mask);
    int used = 0;
    int error = 0;
    void* handle =
        rakit_audio_vorbis_open(unsigned_bytes(bytes), clamp_size(bytes.size()),
                                memory.data() + state_size, work_size, mdct, &used, &error);
    if (handle == nullptr) {
        switch (error) {
        case stb_need_more_data:
            return std::unexpected(VorbisFailure{
                .error = Error::invalid_file,
                .message = "the file ends before the end of its Vorbis headers",
                .need_more_data = true,
            });
        case stb_out_of_memory:
            return invalid(vorbis_memory_message);
        case stb_too_many_channels:
            return invalid("the sound must have 1 or 2 channels");
        case stb_feature_not_supported:
            return invalid("the Vorbis file uses floor type 0, which is not supported");
        default:
            return invalid("the file is not a valid Ogg Vorbis file");
        }
    }
    int channels = 0;
    unsigned int sample_rate = 0;
    rakit_audio_vorbis_info(handle, &channels, &sample_rate);
    if (channels != 1 && channels != 2) {
        return invalid("the sound must have 1 or 2 channels");
    }
    if (sample_rate < min_sound_sample_rate || sample_rate > max_sound_sample_rate) {
        return invalid("the sample rate is not from 1000 to 384000");
    }
    VorbisDecoder decoder;
    decoder.handle_ = handle;
    decoder.state_ = memory.data();
    decoder.channel_count_ = static_cast<std::uint32_t>(channels);
    decoder.sample_rate_ = sample_rate;
    decoder.header_size_ = static_cast<std::size_t>(used);
    rakit_audio_vorbis_save(handle, decoder.state_);
    return decoder;
}

VorbisPacket VorbisDecoder::decode(std::string_view bytes) const noexcept {
    float** channels = nullptr;
    int frames = 0;
    int error = 0;
    const int used = rakit_audio_vorbis_decode(
        handle_, unsigned_bytes(bytes), clamp_size(bytes.size()), &channels, &frames, &error);
    if (frames <= 0 || channels == nullptr) {
        return VorbisPacket{
            .bytes_used = static_cast<std::size_t>(std::max(used, 0)),
            .frame_count = 0,
            .early_frames = 0,
            .channels = nullptr,
        };
    }
    return VorbisPacket{
        .bytes_used = static_cast<std::size_t>(std::max(used, 0)),
        .frame_count = static_cast<std::uint32_t>(frames),
        .early_frames = 0,
        .channels = channels,
    };
}

void VorbisDecoder::restart() const noexcept {
    rakit_audio_vorbis_restore(handle_, state_);
}

VorbisPacket VorbisDecoder::skip(std::string_view bytes) const noexcept {
    int frames = 0;
    int early = 0;
    const int used = rakit_audio_vorbis_skip(handle_, unsigned_bytes(bytes),
                                             clamp_size(bytes.size()), &frames, &early);
    return VorbisPacket{
        .bytes_used = static_cast<std::size_t>(std::max(used, 0)),
        .frame_count = static_cast<std::uint32_t>(std::max(frames, 0)),
        .early_frames = static_cast<std::uint32_t>(std::max(early, 0)),
        .channels = nullptr,
    };
}

void VorbisDecoder::start_at_page() const noexcept {
    rakit_audio_vorbis_set_place(handle_, 0, 0);
}

std::size_t VorbisDecoder::state_size() noexcept {
    return (rakit_audio_vorbis_state_size() + (memory_alignment - 1)) & ~(memory_alignment - 1);
}

void VorbisDecoder::save(std::span<std::byte> state) const noexcept {
    rakit_audio_vorbis_save(handle_, state.data());
}

void VorbisDecoder::restore(std::span<const std::byte> state) const noexcept {
    rakit_audio_vorbis_restore(handle_, state.data());
}

std::expected<DecodedSound, VorbisFailure> decode_vorbis(std::string_view bytes,
                                                         std::span<std::byte> memory,
                                                         const HostAllocator& allocator,
                                                         rkau_memory_tag tag) noexcept {
    const std::expected<VorbisDecoder, VorbisFailure> decoder = VorbisDecoder::open(memory, bytes);
    if (!decoder) {
        return std::unexpected(decoder.error());
    }
    // Two passes: the first one counts the frames, so that the samples get
    // memory of the exact size once.
    const auto each_packet = [&](auto&& use) noexcept {
        std::size_t offset = decoder->header_size();
        while (offset < bytes.size()) {
            const VorbisPacket packet = decoder->decode(bytes.substr(offset));
            if (packet.bytes_used == 0) {
                // The last packet is not complete: the file ends here.
                break;
            }
            offset += packet.bytes_used;
            use(packet);
        }
    };
    std::size_t frame_count = 0;
    each_packet([&](const VorbisPacket& packet) noexcept { frame_count += packet.frame_count; });
    const std::uint32_t channels = decoder->channel_count();
    float* samples = nullptr;
    if (frame_count > 0) {
        if (frame_count > SIZE_MAX / channels) {
            return std::unexpected(VorbisFailure{.error = Error::out_of_memory, .message = {}});
        }
        const std::expected<float*, Error> made =
            allocator.allocate_array<float>(frame_count * channels, tag);
        if (!made) {
            return std::unexpected(VorbisFailure{.error = made.error(), .message = {}});
        }
        samples = *made;
    }
    decoder->restart();
    std::size_t written = 0;
    each_packet([&](const VorbisPacket& packet) noexcept {
        for (std::uint32_t frame = 0; frame < packet.frame_count && written < frame_count;
             ++frame) {
            for (std::uint32_t channel = 0; channel < channels; ++channel) {
                samples[(written * channels) + channel] =
                    safe_sample(packet.channels[channel][frame]);
            }
            ++written;
        }
    });
    // The two passes decode the same frames, so this fills nothing. It keeps
    // the samples defined if they ever do not.
    std::fill(samples + (written * channels), samples + (frame_count * channels), 0.0F);
    return DecodedSound(allocator, tag, samples, frame_count, channels, decoder->sample_rate());
}

bool is_ogg(std::string_view bytes) noexcept {
    return bytes.starts_with("OggS");
}

bool is_vorbis_file(std::string_view bytes) noexcept {
    return RKAU_VORBIS != 0 && is_ogg(bytes);
}

} // namespace rakit::audio::codec
