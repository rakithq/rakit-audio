// The IMA ADPCM decoder of WAV files (WAVE_FORMAT_IMA_ADPCM): it gives the
// frames of one block in order, with no memory of its own, so that a voice
// can decode while it plays.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace rakit::audio::codec {

// The largest step index of IMA ADPCM.
constexpr std::uint32_t ima_max_step_index = 88;

// The bytes of the header of each channel at the start of a block: the
// first sample (16 bits), the step index and one reserved byte.
constexpr std::uint32_t ima_header_size = 4;

// The frames of one block of `block_align` bytes with `channel_count`
// channels: the frame in the headers, and two for each byte after them.
[[nodiscard]] constexpr std::uint32_t ima_block_frames(std::uint32_t block_align,
                                                       std::uint32_t channel_count) noexcept {
    return 1 + ((block_align - (ima_header_size * channel_count)) * 2 / channel_count);
}

// The frames in the first `size` bytes of a block. A part of a block gives
// the frame of its headers and the frames of each whole group of 4 bytes
// for each channel. Gives 0 when the headers are not complete.
[[nodiscard]] std::uint32_t ima_partial_block_frames(std::size_t size,
                                                     std::uint32_t channel_count) noexcept;

// True when the step index in each header of the block at `block` is valid.
[[nodiscard]] bool ima_block_header_valid(const char* block, std::uint32_t channel_count) noexcept;

// Reads the frames of one block in order. The first frame comes from the
// headers. A step index above ima_max_step_index becomes
// ima_max_step_index.
class ImaBlockReader {
  public:
    // Starts at the first frame of the block at `block`, which has
    // `channel_count` channels (1 or 2).
    void start(const char* block, std::uint32_t channel_count) noexcept;

    // The samples of the next frame: one for each channel. Call it at most
    // ima_block_frames() times after a start.
    void next(std::array<float, 2>& out) noexcept;

  private:
    struct Channel {
        std::int32_t sample = 0;
        std::int32_t step_index = 0;
    };

    const char* block_ = nullptr;
    std::uint32_t channel_count_ = 0;
    // The frames that next() gave since the start.
    std::uint32_t frame_ = 0;
    std::array<Channel, 2> channels_{};
};

} // namespace rakit::audio::codec
