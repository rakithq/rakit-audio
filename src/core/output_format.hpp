#pragma once

#include "rakit_audio.h"

#include <cstdint>

namespace rakit::audio {

// The output layouts: stereo, 5.1 and 7.1, in the channel order of
// rkau_context_desc. The desktop WAV writer uses the same checks.
constexpr std::uint32_t stereo_channels = 2;
constexpr std::uint32_t surround_5_1_channels = 6;
constexpr std::uint32_t surround_7_1_channels = 8;

[[nodiscard]] constexpr bool is_supported_channel_count(std::uint32_t channel_count) noexcept {
    return channel_count == stereo_channels || channel_count == surround_5_1_channels ||
           channel_count == surround_7_1_channels;
}

[[nodiscard]] constexpr bool is_supported_sample_rate(std::uint32_t sample_rate) noexcept {
    return sample_rate >= RKAU_MIN_SAMPLE_RATE && sample_rate <= RKAU_MAX_SAMPLE_RATE;
}

} // namespace rakit::audio
