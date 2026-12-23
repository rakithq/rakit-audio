// The helpers of the hot reload tests (rkau_file_changed).
#pragma once

#include "mix_context.hpp"
#include "rakit_audio.h"
#include "wav_bytes.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rakit::test {

// The frames of one game frame of 10 ms.
constexpr std::size_t game_frame = 480;

inline rkau_result file_changed(const MixContext& context, std::string_view path) {
    return rkau_file_changed(context.get(), path.data(), path.size());
}

// Puts `text` in the file at `path` and tells the context.
inline rkau_result change_file(MixContext& context, const std::string& path,
                               std::string_view text) {
    context.host.files.add(path, std::string(text));
    return file_changed(context, path);
}

// A float mono WAV file of `frames` frames with the value `value`: the output
// is then the gain of the sound times the value.
inline std::string constant_wav(double value, std::size_t frames,
                                std::uint32_t sample_rate = 48000) {
    return make_wav(
        WavSpec{
            .encoding = WavEncoding::float32,
            .channel_count = 1,
            .sample_rate = sample_rate,
        },
        std::vector<double>(frames, value));
}

// The left sample at the end of a game frame: an update, then 10 ms of
// output, which is longer than each ramp of a change.
inline double level_after_frame(const MixContext& context) {
    context.update(0.01F);
    return static_cast<double>(context.render_left(game_frame).back());
}

// Whether a level or a sample has the expected value.
inline bool near(double actual, double expected) {
    return std::abs(actual - expected) <= 1e-4;
}
inline bool near(float actual, double expected) {
    return near(static_cast<double>(actual), expected);
}

inline double gain_of(double decibels) {
    return std::pow(10.0, decibels / 20.0);
}

} // namespace rakit::test
