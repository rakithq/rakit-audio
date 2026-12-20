// The WAV decoder: the bytes of a WAV file in, float samples out.
#pragma once

#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>

namespace rakit::audio::codec {

// The lowest and the highest sample rate of a sound file, in frames per
// second.
constexpr std::uint32_t min_sound_sample_rate = 1000;
constexpr std::uint32_t max_sound_sample_rate = 384000;

// The samples of a sound in memory from the host allocator.
class DecodedSound {
  public:
    DecodedSound() noexcept = default;
    DecodedSound(const HostAllocator& allocator, rkau_memory_tag tag, float* samples,
                 std::size_t frame_count, std::uint32_t channel_count,
                 std::uint32_t sample_rate) noexcept
        : allocator_(allocator), tag_(tag), samples_(samples), frame_count_(frame_count),
          channel_count_(channel_count), sample_rate_(sample_rate) {}
    DecodedSound(DecodedSound&& other) noexcept;
    DecodedSound& operator=(DecodedSound&& other) noexcept;
    DecodedSound(const DecodedSound&) = delete;
    DecodedSound& operator=(const DecodedSound&) = delete;
    ~DecodedSound() { release(); }

    // Interleaved: channel_count() samples for each frame.
    [[nodiscard]] const float* samples() const noexcept { return samples_; }
    [[nodiscard]] std::size_t frame_count() const noexcept { return frame_count_; }
    // 1 or 2.
    [[nodiscard]] std::uint32_t channel_count() const noexcept { return channel_count_; }
    [[nodiscard]] std::uint32_t sample_rate() const noexcept { return sample_rate_; }

  private:
    void release() noexcept;

    HostAllocator allocator_{rkau_allocator{}};
    rkau_memory_tag tag_ = 0;
    float* samples_ = nullptr;
    std::size_t frame_count_ = 0;
    std::uint32_t channel_count_ = 0;
    std::uint32_t sample_rate_ = 0;
};

// A float sample from a file, made safe for the mix: a value that is not
// finite becomes 0, and one larger than 65536 becomes 65536, so that a
// broken file cannot make the mix infinite.
[[nodiscard]] float safe_sample(float value) noexcept;

// Copies `count` samples from `from` to `out`, each one as safe_sample()
// gives it.
void copy_safe_samples(const float* from, std::size_t count, float* out) noexcept;

// Why a decode failed: Error::out_of_memory, or Error::invalid_file with a
// message for the author of the file.
struct WavFailure {
    Error error = Error::invalid_file;
    std::string_view message;
    // Only from read_wav_layout(): the bytes end before the samples start.
    bool need_more_data = false;
};

// The format code of IMA ADPCM samples.
constexpr std::uint32_t wav_format_ima_adpcm = 0x11;

// The sample format of a WAV file.
struct WavFormat {
    // WAVE_FORMAT_PCM (1), WAVE_FORMAT_IEEE_FLOAT (3) or
    // WAVE_FORMAT_IMA_ADPCM (0x11).
    std::uint32_t code = 0;
    std::uint32_t channel_count = 0;
    std::uint32_t sample_rate = 0;
    // The bytes of one frame, or of one block of IMA ADPCM.
    std::uint32_t block_align = 0;
    std::uint32_t bits = 0;
    // The frames of one block of IMA ADPCM, else 1.
    std::uint32_t block_frames = 1;
};

// Where the samples of a WAV file are.
struct WavLayout {
    WavFormat format;
    // The offset of the first sample in the file.
    std::size_t data_offset = 0;
    // The size of the data chunk as the file gives it. It can be more than
    // the file has.
    std::uint64_t data_size = 0;
    // The frame count of the "fact" chunk, when the file has one before its
    // data chunk.
    bool has_fact = false;
    std::uint64_t fact_frames = 0;
};

// The frames of a file with `layout` whose data chunk has `data_size`
// bytes: whole frames of PCM and float samples, and for IMA ADPCM the frames
// of the whole blocks and of a part of a block at the end, at most the
// frame count of the "fact" chunk.
[[nodiscard]] std::uint64_t wav_frame_count(const WavLayout& layout,
                                            std::uint64_t data_size) noexcept;

// Reads the chunks of a WAV file up to its first sample, with the same
// checks as decode_wav(). `bytes` can be only the start of a file of
// `file_size` bytes: when they end before the first sample, the failure has
// need_more_data set.
[[nodiscard]] std::expected<WavLayout, WavFailure>
read_wav_layout(std::string_view bytes, std::uint64_t file_size) noexcept;

// Checks the samples of the WAV file `bytes` with `layout` and gives its
// frame count: each block of IMA ADPCM with frames must have step indexes of
// 88 or less.
[[nodiscard]] std::expected<std::uint64_t, WavFailure>
check_wav_samples(std::string_view bytes, const WavLayout& layout) noexcept;

// The value of the sample at `bytes`, which has the format `format`.
[[nodiscard]] float wav_sample(const char* bytes, const WavFormat& format) noexcept;

// Decodes a WAV file with PCM samples of 16 or 24 bits, float samples of
// 32 bits or IMA ADPCM samples of 4 bits (WAVE_FORMAT_PCM,
// WAVE_FORMAT_IEEE_FLOAT, WAVE_FORMAT_EXTENSIBLE or WAVE_FORMAT_IMA_ADPCM),
// with 1 or 2 channels. A block of IMA ADPCM with a step index above 88
// makes the file invalid. A data chunk that is
// longer than the file gives the frames that the file has. A float sample
// that is not finite becomes 0, and one larger than 65536 becomes 65536, so
// that a broken file cannot make the mix infinite.
// The samples get memory from `allocator` with `tag`.
[[nodiscard]] std::expected<DecodedSound, WavFailure>
decode_wav(std::string_view bytes, const HostAllocator& allocator, rkau_memory_tag tag) noexcept;

} // namespace rakit::audio::codec
