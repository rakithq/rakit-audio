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

// Why a decode failed: Error::out_of_memory, or Error::invalid_file with a
// message for the author of the file.
struct WavFailure {
    Error error = Error::invalid_file;
    std::string_view message;
};

// Decodes a WAV file with PCM samples of 16 or 24 bits or float samples of
// 32 bits (WAVE_FORMAT_PCM, WAVE_FORMAT_IEEE_FLOAT or
// WAVE_FORMAT_EXTENSIBLE), with 1 or 2 channels. A data chunk that is
// longer than the file gives the frames that the file has. A float sample
// that is not finite becomes 0, and one larger than 65536 becomes 65536, so
// that a broken file cannot make the mix infinite.
// The samples get memory from `allocator` with `tag`.
[[nodiscard]] std::expected<DecodedSound, WavFailure>
decode_wav(std::string_view bytes, const HostAllocator& allocator, rkau_memory_tag tag) noexcept;

} // namespace rakit::audio::codec
