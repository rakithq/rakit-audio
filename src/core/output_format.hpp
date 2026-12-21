#pragma once

#include "rakit_audio.h"

#include <array>
#include <cstdint>

namespace rakit::audio {

// An output layout: its channel count, and its speaker positions as a WAV
// (WAVE_FORMAT_EXTENSIBLE) channel mask. The channels come in the order of
// rkau_context_desc: front left, front right, front center, low frequency,
// back left, back right, side left, side right.
struct OutputLayout {
    std::uint32_t channel_count;
    std::uint32_t channel_mask;
};

// Stereo, 5.1 and 7.1. The desktop WAV writer uses the same layouts.
constexpr std::array output_layouts{
    OutputLayout{.channel_count = 2, .channel_mask = 0x3},
    OutputLayout{.channel_count = 6, .channel_mask = 0x3F},
    OutputLayout{.channel_count = 8, .channel_mask = 0x63F},
};

// The index of the low frequency channel in a layout that has one.
constexpr std::uint32_t low_frequency_channel = 3;

// The layout with `channel_count` channels, or null when there is none.
[[nodiscard]] constexpr const OutputLayout*
find_output_layout(std::uint32_t channel_count) noexcept {
    for (const OutputLayout& layout : output_layouts) {
        if (layout.channel_count == channel_count) {
            return &layout;
        }
    }
    return nullptr;
}

[[nodiscard]] constexpr bool is_supported_channel_count(std::uint32_t channel_count) noexcept {
    return find_output_layout(channel_count) != nullptr;
}

[[nodiscard]] constexpr bool is_supported_sample_rate(std::uint32_t sample_rate) noexcept {
    return sample_rate >= RKAU_MIN_SAMPLE_RATE && sample_rate <= RKAU_MAX_SAMPLE_RATE;
}

} // namespace rakit::audio
