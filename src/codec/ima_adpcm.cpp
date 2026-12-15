#include "codec/ima_adpcm.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio::codec {
namespace {

// The step sizes and the step index changes of the IMA ADPCM standard
// (IMA Digital Audio Focus and Technical Working Groups, 1992).
constexpr std::array<std::uint32_t, ima_max_step_index + 1> step_sizes{
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,
    25,    28,    31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,
    88,    97,    107,   118,   130,   143,   157,   173,   190,   209,   230,   253,   279,
    307,   337,   371,   408,   449,   494,   544,   598,   658,   724,   796,   876,   963,
    1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,  2272,  2499,  2749,  3024,  3327,
    3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,  9493,  10442, 11487,
    12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
};
constexpr std::array<std::int32_t, 8> index_changes{-1, -1, -1, -1, 2, 4, 6, 8};
// The bits of a nibble that give the size of the change.
constexpr std::uint32_t magnitude_bits = 7;

constexpr std::int32_t min_sample = -32768;
constexpr std::int32_t max_sample = 32767;
constexpr float sample_scale = 1.0F / 32768.0F;
// The bytes of one group of nibbles of one channel: 8 frames.
constexpr std::uint32_t group_size = 4;
constexpr std::uint32_t group_frames = 8;
// The bit of a nibble that makes the change negative.
constexpr std::uint32_t sign_bit = 8;

std::uint32_t byte_at(const char* bytes, std::size_t index) noexcept {
    return static_cast<unsigned char>(bytes[index]);
}

} // namespace

std::uint32_t ima_partial_block_frames(std::size_t size, std::uint32_t channel_count) noexcept {
    const std::size_t header = std::size_t{ima_header_size} * channel_count;
    if (size < header) {
        return 0;
    }
    const std::size_t groups = (size - header) / (std::size_t{group_size} * channel_count);
    return static_cast<std::uint32_t>(1 + (groups * group_frames));
}

bool ima_block_header_valid(const char* block, std::uint32_t channel_count) noexcept {
    for (std::uint32_t channel = 0; channel < channel_count; ++channel) {
        if (byte_at(block, (std::size_t{channel} * ima_header_size) + 2) > ima_max_step_index) {
            return false;
        }
    }
    return true;
}

void ImaBlockReader::start(const char* block, std::uint32_t channel_count) noexcept {
    block_ = block;
    channel_count_ = channel_count;
    frame_ = 0;
    const std::span<Channel> channels(channels_);
    for (std::uint32_t channel = 0; channel < channel_count; ++channel) {
        const std::size_t header = std::size_t{channel} * ima_header_size;
        const auto first =
            static_cast<std::int16_t>(byte_at(block, header) | (byte_at(block, header + 1) << 8U));
        channels[channel] = Channel{
            .sample = first,
            .step_index =
                static_cast<std::int32_t>(std::min(byte_at(block, header + 2), ima_max_step_index)),
        };
    }
}

void ImaBlockReader::next(std::array<float, 2>& out) noexcept {
    const std::span<Channel> channels(channels_);
    if (frame_ > 0) {
        // The nibbles come in groups of 4 bytes for each channel, one
        // channel after the other; the low nibble of a byte is first.
        const std::uint32_t index = frame_ - 1;
        const std::size_t group_start =
            (std::size_t{ima_header_size} * channel_count_) +
            (std::size_t{index / group_frames} * group_size * channel_count_);
        const std::uint32_t in_group = index % group_frames;
        for (std::uint32_t channel = 0; channel < channel_count_; ++channel) {
            const std::uint32_t byte =
                byte_at(block_, group_start + (std::size_t{channel} * group_size) + (in_group / 2));
            const std::uint32_t nibble = (in_group % 2 == 0) ? (byte & 0xFU) : (byte >> 4U);
            Channel& state = channels[channel];
            const std::uint32_t step =
                std::span(step_sizes)[static_cast<std::size_t>(state.step_index)];
            std::uint32_t difference = step >> 3U;
            if ((nibble & 4U) != 0) {
                difference += step;
            }
            if ((nibble & 2U) != 0) {
                difference += step >> 1U;
            }
            if ((nibble & 1U) != 0) {
                difference += step >> 2U;
            }
            const auto change = static_cast<std::int32_t>(difference);
            state.sample += (nibble & sign_bit) != 0 ? -change : change;
            state.sample = std::clamp(state.sample, min_sample, max_sample);
            state.step_index =
                std::clamp(state.step_index + std::span(index_changes)[nibble & magnitude_bits], 0,
                           static_cast<std::int32_t>(ima_max_step_index));
        }
    }
    ++frame_;
    const std::span<float> samples(out);
    for (std::uint32_t channel = 0; channel < channel_count_; ++channel) {
        samples[channel] = static_cast<float>(channels[channel].sample) * sample_scale;
    }
}

} // namespace rakit::audio::codec
