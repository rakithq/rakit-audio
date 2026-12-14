// Small helpers for tests that compare audio with the files of the golden
// folder. The test target defines RAKIT_AUDIO_GOLDEN_DIR.
#pragma once

#include "golden_wav.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace rakit::test {

// The bytes of a file of the golden folder, or no bytes.
inline std::string golden_bytes(std::string_view name) {
    const std::optional<std::string> bytes =
        read_file_bytes(std::string(RAKIT_AUDIO_GOLDEN_DIR) + "/" + std::string(name));
    return bytes.value_or(std::string());
}

// A float WAV file of the golden folder, or no audio.
inline WavAudio golden_audio(std::string_view name) {
    return read_wav(std::string(RAKIT_AUDIO_GOLDEN_DIR) + "/" + std::string(name))
        .value_or(WavAudio{});
}

// The largest magnitude of the samples.
inline float peak(std::span<const float> samples) {
    float largest = 0.0F;
    for (const float sample : samples) {
        largest = std::fmax(largest, std::fabs(sample));
    }
    return largest;
}

// The largest difference of two sample lists, or infinity for lists of two
// sizes.
inline float max_difference(std::span<const float> actual, std::span<const float> wanted) {
    if (actual.size() != wanted.size()) {
        return INFINITY;
    }
    float largest = 0.0F;
    for (std::size_t index = 0; index < actual.size(); ++index) {
        largest = std::fmax(largest, std::fabs(actual[index] - wanted[index]));
    }
    return largest;
}

} // namespace rakit::test
