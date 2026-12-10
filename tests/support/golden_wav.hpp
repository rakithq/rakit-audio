// Golden WAV compare: checks rendered audio against a reviewed WAV file in
// the repository, sample by sample, with a small tolerance.
//
// This is test support of Rakit Audio only, not a family file (spec, Testing
// Decisions). It reads and writes WAV files with its own code, not with the
// desktop WAV writer of the library, so that it can check that writer.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rakit::test {

// Audio as 32-bit float samples.
struct WavAudio {
    std::uint32_t sample_rate = 0;
    std::uint32_t channel_count = 0;
    // Interleaved: channel_count samples for each frame.
    std::vector<float> samples;

    [[nodiscard]] std::size_t frame_count() const noexcept {
        return channel_count == 0 ? 0 : samples.size() / channel_count;
    }
};

// The largest difference of one sample that a compare accepts by default:
// about -100 dB, far below what a person can hear.
constexpr float default_wav_tolerance = 1e-5F;

// A path from UTF-8 text, also on Windows, where a narrow path uses the
// code page of the system.
std::filesystem::path utf8_path(std::string_view utf8);

// Reads all bytes of a file. `path` is UTF-8. Gives no value when the file
// cannot be read.
std::optional<std::string> read_file_bytes(std::string_view path);

// Reads a 32-bit float WAV file (format 3, or WAVE_FORMAT_EXTENSIBLE with
// the float sub-format). `path` is UTF-8. Gives no value for a file that is
// missing, broken or in another format.
std::optional<WavAudio> read_wav(std::string_view path);

// Writes `audio` as a 32-bit float WAV file (format 3). `path` is UTF-8.
// Gives true on success.
bool write_wav(std::string_view path, const WavAudio& audio);

// Compares `actual` with the golden file <folder>/<name>.wav: the same
// sample rate, channel count and frame count, and each sample within
// `tolerance`. On a difference, prints the cause and writes `actual` to
// <folder>/<name>.actual.wav. When only the samples are different, it also
// writes <folder>/<name>.diff.wav (actual minus golden), so that a person can
// hear and see the difference. It first removes these two files from an
// earlier run. Gives true when they match. A missing golden file is a
// difference.
bool matches_golden_wav(std::string_view folder, std::string_view name, const WavAudio& actual,
                        float tolerance = default_wav_tolerance);

} // namespace rakit::test
