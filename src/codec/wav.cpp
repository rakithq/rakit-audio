#include "codec/wav.hpp"

#include "codec/ima_adpcm.hpp"
#include "codec/riff.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <span>
#include <string_view>
#include <utility>

namespace rakit::audio::codec {
namespace {

constexpr std::uint16_t format_pcm = 1;
constexpr std::uint16_t format_float = 3;
constexpr std::uint16_t format_extensible = 0xFFFE;

// The bytes of the KSDATAFORMAT_SUBTYPE GUIDs after their first two bytes,
// which hold the format code.
constexpr std::size_t subformat_tail_size = 14;
constexpr std::string_view subformat_tail{
    "\x00\x00\x00\x00\x10\x00\x80\x00\x00\xAA\x00\x38\x9B\x71", subformat_tail_size};

// The fields of a "fmt " chunk up to the bits per sample, and up to the
// sub-format GUID of WAVE_FORMAT_EXTENSIBLE.
constexpr std::size_t format_size = 16;
constexpr std::size_t extensible_format_size = 40;
constexpr std::size_t subformat_offset = 24;
// The fields of an IMA ADPCM "fmt " chunk up to the frames of one block.
constexpr std::size_t ima_format_size = 20;
constexpr std::size_t block_frames_offset = 18;

constexpr std::uint32_t bits_16 = 16;
constexpr std::uint32_t bits_24 = 24;
constexpr std::uint32_t bits_32 = 32;
constexpr std::uint32_t bits_4 = 4;
constexpr unsigned bits_per_byte = 8;
// The largest magnitude of a float sample: the sum of 65536 voices at this
// level is still finite.
constexpr float max_float_sample = 65536.0F;
// The offsets of the fields of a "fmt " chunk.
constexpr std::size_t block_align_offset = 12;
constexpr std::size_t bits_offset = 14;
// The offset of "WAVE" in the RIFF header.
constexpr std::size_t wave_offset = 8;

std::unexpected<WavFailure> invalid(std::string_view message) noexcept {
    return std::unexpected(WavFailure{.error = Error::invalid_file, .message = message});
}

// The checks of the channels and the sample rate, which all formats share.
std::expected<WavFormat, WavFailure> check_channels_and_rate(const WavFormat& format) noexcept {
    if (format.channel_count != 1 && format.channel_count != 2) {
        return invalid("the sound must have 1 or 2 channels");
    }
    if (format.sample_rate < min_sound_sample_rate || format.sample_rate > max_sound_sample_rate) {
        return invalid("the sample rate is not from 1000 to 384000");
    }
    return format;
}

std::expected<WavFormat, WavFailure> read_ima_format(std::string_view chunk,
                                                     WavFormat format) noexcept {
    if (chunk.size() < ima_format_size || format.bits != bits_4) {
        return invalid("the IMA ADPCM format chunk is not complete");
    }
    const std::expected<WavFormat, WavFailure> checked = check_channels_and_rate(format);
    if (!checked) {
        return checked;
    }
    // A block has the headers of all channels and whole groups of 4 bytes
    // for each channel.
    const std::uint32_t header = ima_header_size * format.channel_count;
    if (format.block_align <= header || format.block_align % header != 0) {
        return invalid("the block align does not agree with the IMA ADPCM format");
    }
    format.block_frames = ima_block_frames(format.block_align, format.channel_count);
    if (read_u16(chunk, block_frames_offset) != format.block_frames) {
        return invalid("the frames of a block do not agree with the block align");
    }
    return format;
}

// Reads the frame count of a "fact" chunk.
void read_fact(std::string_view chunk_id, std::string_view chunk, bool& has_fact,
               std::uint64_t& fact_frames) noexcept {
    if (chunk_id == "fact" && chunk.size() >= 4) {
        has_fact = true;
        fact_frames = read_u32(chunk, 0);
    }
}

std::expected<WavFormat, WavFailure> read_format(std::string_view chunk) noexcept {
    if (chunk.size() < format_size) {
        return invalid("the format chunk is too short");
    }
    WavFormat format{
        .code = read_u16(chunk, 0),
        .channel_count = read_u16(chunk, 2),
        .sample_rate = read_u32(chunk, 4),
        .block_align = read_u16(chunk, block_align_offset),
        .bits = read_u16(chunk, bits_offset),
    };
    if (format.code == format_extensible) {
        if (chunk.size() < extensible_format_size ||
            chunk.substr(subformat_offset + 2, subformat_tail.size()) != subformat_tail) {
            return invalid("the sample format is not PCM or float");
        }
        format.code = read_u16(chunk, subformat_offset);
    }
    if (format.code == wav_format_ima_adpcm) {
        return read_ima_format(chunk, format);
    }
    const bool pcm =
        format.code == format_pcm && (format.bits == bits_16 || format.bits == bits_24);
    const bool floating = format.code == format_float && format.bits == bits_32;
    if (!pcm && !floating) {
        return invalid("the sample format is not 16-bit or 24-bit PCM, 32-bit float or IMA ADPCM");
    }
    const std::expected<WavFormat, WavFailure> checked = check_channels_and_rate(format);
    if (!checked) {
        return checked;
    }
    if (format.block_align != format.channel_count * format.bits / bits_per_byte) {
        return invalid("the block align does not agree with the sample format");
    }
    return format;
}

} // namespace

float wav_sample(const char* bytes, const WavFormat& format) noexcept {
    constexpr float scale_16 = 1.0F / 32768.0F;
    constexpr float scale_24 = 1.0F / 8388608.0F;
    constexpr unsigned shift_8 = 8;
    constexpr unsigned shift_16 = 16;
    constexpr unsigned shift_24 = 24;
    const auto byte = [bytes](std::size_t index) noexcept {
        return static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[index]));
    };
    if (format.code == format_float) {
        const std::uint32_t bits =
            byte(0) | (byte(1) << shift_8) | (byte(2) << shift_16) | (byte(3) << shift_24);
        float value = 0.0F;
        std::memcpy(&value, &bits, sizeof(value));
        return safe_sample(value);
    }
    if (format.bits == bits_16) {
        const auto value = static_cast<std::int16_t>(byte(0) | (byte(1) << shift_8));
        return static_cast<float>(value) * scale_16;
    }
    // 24 bits in two's complement: a value with the top bit set is
    // negative.
    constexpr std::int32_t sign_bit = 0x800000;
    constexpr std::int32_t range = 0x1000000;
    auto value = static_cast<std::int32_t>(byte(0) | (byte(1) << shift_8) | (byte(2) << shift_16));
    if (value >= sign_bit) {
        value -= range;
    }
    return static_cast<float>(value) * scale_24;
}

float safe_sample(float value) noexcept {
    if (!std::isfinite(value)) {
        return 0.0F;
    }
    return std::clamp(value, -max_float_sample, max_float_sample);
}

void copy_safe_samples(const float* from, std::size_t count, float* out) noexcept {
    // Almost all sounds have only safe samples. A loop with no branches finds
    // that out for many samples at a time. The comparison is false for a
    // value that is not a number.
    std::uint32_t unsafe = 0;
    for (std::size_t index = 0; index < count; ++index) {
        unsafe |= std::abs(from[index]) <= max_float_sample ? 0U : 1U;
    }
    if (unsafe == 0) {
        std::copy_n(from, count, out);
        return;
    }
    std::transform(from, from + count, out, safe_sample);
}

DecodedSound::DecodedSound(DecodedSound&& other) noexcept
    : allocator_(other.allocator_), tag_(other.tag_),
      samples_(std::exchange(other.samples_, nullptr)),
      frame_count_(std::exchange(other.frame_count_, 0)),
      channel_count_(std::exchange(other.channel_count_, 0)),
      sample_rate_(std::exchange(other.sample_rate_, 0)) {}

DecodedSound& DecodedSound::operator=(DecodedSound&& other) noexcept {
    if (this != &other) {
        release();
        allocator_ = other.allocator_;
        tag_ = other.tag_;
        samples_ = std::exchange(other.samples_, nullptr);
        frame_count_ = std::exchange(other.frame_count_, 0);
        channel_count_ = std::exchange(other.channel_count_, 0);
        sample_rate_ = std::exchange(other.sample_rate_, 0);
    }
    return *this;
}

void DecodedSound::release() noexcept {
    if (samples_ != nullptr) {
        allocator_.deallocate_array(samples_, frame_count_ * channel_count_, tag_);
        samples_ = nullptr;
    }
}

std::expected<WavLayout, WavFailure> read_wav_layout(std::string_view bytes,
                                                     std::uint64_t file_size) noexcept {
    // The bytes can be only the start of the file. A chunk that goes past
    // them needs more bytes, when the file has more.
    const bool whole_file = bytes.size() >= file_size;
    const auto need_more = [](std::string_view message) noexcept {
        return std::unexpected(
            WavFailure{.error = Error::invalid_file, .message = message, .need_more_data = true});
    };
    if (bytes.size() < riff_header_size) {
        return whole_file ? invalid("the file is not a WAV file")
                          : need_more("the file ends before the end of its WAV header");
    }
    if (!bytes.starts_with("RIFF") || bytes.substr(wave_offset, 4) != "WAVE") {
        return invalid("the file is not a WAV file");
    }
    std::expected<WavFormat, WavFailure> format = invalid("the file has no format chunk");
    bool has_fact = false;
    std::uint64_t fact_frames = 0;
    std::size_t offset = riff_header_size;
    while (bytes.size() - offset >= chunk_header_size) {
        const std::string_view chunk_id = bytes.substr(offset, 4);
        const std::size_t size = read_u32(bytes, offset + 4);
        offset += chunk_header_size;
        if (chunk_id == "data") {
            if (!format) {
                return std::unexpected(format.error());
            }
            return WavLayout{
                .format = *format,
                .data_offset = offset,
                .data_size = size,
                .has_fact = has_fact,
                .fact_frames = fact_frames,
            };
        }
        // A chunk can claim more bytes than the file has.
        const std::string_view chunk = bytes.substr(offset, size);
        if (chunk_id == "fmt ") {
            if (chunk.size() < size && !whole_file) {
                return need_more("the file ends before the end of its WAV header");
            }
            format = read_format(chunk);
            if (!format) {
                return std::unexpected(format.error());
            }
        }
        read_fact(chunk_id, chunk, has_fact, fact_frames);
        // Chunks have an even size: an odd chunk has one byte of padding.
        if (size >= bytes.size() - offset) {
            offset = bytes.size();
            break;
        }
        offset += size + (size % 2);
    }
    if (!whole_file && offset < file_size) {
        return need_more("the file ends before the end of its WAV header");
    }
    return invalid("the file has no data chunk");
}

std::uint64_t wav_frame_count(const WavLayout& layout, std::uint64_t data_size) noexcept {
    const WavFormat& format = layout.format;
    if (format.code != wav_format_ima_adpcm) {
        return data_size / format.block_align;
    }
    const std::uint64_t whole_blocks = data_size / format.block_align;
    const std::uint64_t frames =
        (whole_blocks * format.block_frames) +
        ima_partial_block_frames(static_cast<std::size_t>(data_size % format.block_align),
                                 format.channel_count);
    // The last block of IMA ADPCM is often not full: the "fact" chunk gives
    // the frames that the file has.
    return layout.has_fact ? std::min(frames, layout.fact_frames) : frames;
}

std::expected<std::uint64_t, WavFailure> check_wav_samples(std::string_view bytes,
                                                           const WavLayout& layout) noexcept {
    const WavFormat& format = layout.format;
    const std::string_view chunk = bytes.substr(layout.data_offset, layout.data_size);
    const std::uint64_t frame_count = wav_frame_count(layout, chunk.size());
    if (format.code == wav_format_ima_adpcm) {
        for (std::size_t block = 0; block * format.block_frames < frame_count; ++block) {
            if (!ima_block_header_valid(chunk.data() + (block * format.block_align),
                                        format.channel_count)) {
                return invalid("a block of the IMA ADPCM samples has a step index above 88");
            }
        }
    }
    return frame_count;
}

std::expected<DecodedSound, WavFailure>
decode_wav(std::string_view bytes, const HostAllocator& allocator, rkau_memory_tag tag) noexcept {
    const std::expected<WavLayout, WavFailure> layout = read_wav_layout(bytes, bytes.size());
    if (!layout) {
        return std::unexpected(layout.error());
    }
    const std::expected<std::uint64_t, WavFailure> checked = check_wav_samples(bytes, *layout);
    if (!checked) {
        return std::unexpected(checked.error());
    }
    const WavFormat& format = layout->format;
    const std::string_view chunk = bytes.substr(layout->data_offset, layout->data_size);
    const auto frame_count = static_cast<std::size_t>(*checked);
    const bool adpcm = format.code == wav_format_ima_adpcm;
    const std::size_t sample_count = frame_count * format.channel_count;
    float* samples = nullptr;
    if (sample_count > 0) {
        const std::expected<float*, Error> memory =
            allocator.allocate_array<float>(sample_count, tag);
        if (!memory) {
            return std::unexpected(WavFailure{.error = memory.error(), .message = {}});
        }
        samples = *memory;
    }
    if (adpcm) {
        ImaBlockReader reader;
        std::array<float, 2> frame{};
        const std::span<const float> frame_samples(frame);
        for (std::size_t index = 0; index < frame_count; ++index) {
            const std::size_t in_block = index % format.block_frames;
            if (in_block == 0) {
                reader.start(chunk.data() + (index / format.block_frames * format.block_align),
                             format.channel_count);
            }
            reader.next(frame);
            for (std::uint32_t channel = 0; channel < format.channel_count; ++channel) {
                samples[(index * format.channel_count) + channel] = frame_samples[channel];
            }
        }
    } else {
        const std::size_t sample_size = format.bits / bits_per_byte;
        for (std::size_t index = 0; index < sample_count; ++index) {
            samples[index] = wav_sample(chunk.data() + (index * sample_size), format);
        }
    }
    return DecodedSound(allocator, tag, samples, frame_count, format.channel_count,
                        format.sample_rate);
}

} // namespace rakit::audio::codec
