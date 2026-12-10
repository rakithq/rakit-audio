#include "golden_wav.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <ios>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace rakit::test {
namespace {

constexpr std::uint16_t format_float = 3;
constexpr std::uint16_t format_extensible = 0xFFFE;
constexpr std::uint16_t float_bits = 32;
// The sub-format GUID of float samples in WAVE_FORMAT_EXTENSIBLE, after its
// first two bytes (the format number, 3).
constexpr std::string_view float_guid_tail{
    "\x00\x00\x00\x00\x10\x00\x80\x00\x00\xAA\x00\x38\x9B\x71", 14};

std::uint16_t read_u16(std::string_view bytes, std::size_t offset) noexcept {
    const auto low = static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset]));
    const auto high = static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 1]));
    return static_cast<std::uint16_t>(low | (high << 8U));
}

std::uint32_t read_u32(std::string_view bytes, std::size_t offset) noexcept {
    return static_cast<std::uint32_t>(read_u16(bytes, offset)) |
           (static_cast<std::uint32_t>(read_u16(bytes, offset + 2)) << 16U);
}

void append_u16(std::string& out, std::uint32_t value) {
    out += static_cast<char>(value & 0xFFU);
    out += static_cast<char>((value >> 8U) & 0xFFU);
}

void append_u32(std::string& out, std::uint32_t value) {
    append_u16(out, value & 0xFFFFU);
    append_u16(out, value >> 16U);
}

std::string file_name(std::string_view folder, std::string_view name, std::string_view suffix) {
    std::string path(folder);
    path += '/';
    path += name;
    path += suffix;
    return path;
}

// Reads the "fmt " chunk into the rate and channels of `audio`. Gives false
// for a format other than 32-bit float.
bool read_format(std::string_view chunk, WavAudio& audio) noexcept {
    constexpr std::size_t base_size = 16;
    constexpr std::size_t extensible_size = 40;
    if (chunk.size() < base_size) {
        return false;
    }
    const std::uint16_t format = read_u16(chunk, 0);
    const bool is_float =
        format == format_float ||
        (format == format_extensible && chunk.size() >= extensible_size &&
         read_u16(chunk, 24) == format_float && chunk.substr(26, 14) == float_guid_tail);
    if (!is_float || read_u16(chunk, 14) != float_bits) {
        return false;
    }
    audio.channel_count = read_u16(chunk, 2);
    audio.sample_rate = read_u32(chunk, 4);
    return audio.channel_count > 0;
}

// Reads the "data" chunk into the samples of `audio`, after read_format().
// Gives false for data that is not whole frames.
bool read_samples(std::string_view chunk, WavAudio& audio) {
    if (audio.channel_count == 0) {
        return false;
    }
    const std::size_t count = chunk.size() / sizeof(float);
    audio.samples.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        audio.samples[i] = std::bit_cast<float>(read_u32(chunk, i * sizeof(float)));
    }
    return count % audio.channel_count == 0;
}

} // namespace

std::filesystem::path utf8_path(std::string_view utf8) {
    return {std::u8string(utf8.begin(), utf8.end())};
}

std::optional<std::string> read_file_bytes(std::string_view path) {
    // Read with one read() call: GCC 14 at -O3 gives a false null pointer
    // warning for istreambuf_iterator.
    std::ifstream file(utf8_path(path), std::ios::binary | std::ios::ate);
    const std::streamoff file_size = file.tellg();
    if (!file || file_size < 0) {
        return std::nullopt;
    }
    std::string bytes(static_cast<std::size_t>(file_size), '\0');
    file.seekg(0);
    file.read(bytes.data(), file_size);
    if (!file) {
        return std::nullopt;
    }
    return bytes;
}

std::optional<WavAudio> read_wav(std::string_view path) {
    const std::optional<std::string> bytes = read_file_bytes(path);
    if (!bytes) {
        return std::nullopt;
    }
    const std::string_view view(*bytes);
    constexpr std::size_t riff_header = 12;
    constexpr std::size_t chunk_header = 8;
    if (view.size() < riff_header || !view.starts_with("RIFF") || view.substr(8, 4) != "WAVE") {
        return std::nullopt;
    }
    WavAudio audio;
    std::size_t offset = riff_header;
    while (offset + chunk_header <= view.size()) {
        const std::string_view chunk_id = view.substr(offset, 4);
        const std::size_t size = read_u32(view, offset + 4);
        const std::size_t body = offset + chunk_header;
        if (size > view.size() - body) {
            return std::nullopt;
        }
        if (chunk_id == "fmt ") {
            if (!read_format(view.substr(body, size), audio)) {
                return std::nullopt;
            }
        } else if (chunk_id == "data") {
            if (!read_samples(view.substr(body, size), audio)) {
                return std::nullopt;
            }
            return audio;
        }
        // Chunks have an even size: an odd chunk has one pad byte.
        offset = body + size + (size % 2);
    }
    return std::nullopt;
}

bool write_wav(std::string_view path, const WavAudio& audio) {
    const std::size_t data_size = audio.samples.size() * sizeof(float);
    constexpr std::size_t header_size = 36;
    const std::uint32_t block_align = audio.channel_count * sizeof(float);
    std::string bytes = "RIFF";
    bytes.reserve(header_size + 8 + data_size);
    append_u32(bytes, static_cast<std::uint32_t>(header_size + data_size));
    bytes += "WAVEfmt ";
    append_u32(bytes, 16);
    append_u16(bytes, format_float);
    append_u16(bytes, audio.channel_count);
    append_u32(bytes, audio.sample_rate);
    append_u32(bytes, audio.sample_rate * block_align);
    append_u16(bytes, block_align);
    append_u16(bytes, float_bits);
    bytes += "data";
    append_u32(bytes, static_cast<std::uint32_t>(data_size));
    for (const float sample : audio.samples) {
        append_u32(bytes, std::bit_cast<std::uint32_t>(sample));
    }
    std::ofstream file(utf8_path(path), std::ios::binary);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return file.good();
}

bool matches_golden_wav(std::string_view folder, std::string_view name, const WavAudio& actual,
                        float tolerance) {
    const std::string golden_path = file_name(folder, name, ".wav");
    const std::string actual_path = file_name(folder, name, ".actual.wav");
    const std::string diff_path = file_name(folder, name, ".diff.wav");
    // Files of an earlier failed run would show an old failure as current.
    std::error_code ignored;
    std::filesystem::remove(utf8_path(actual_path), ignored);
    std::filesystem::remove(utf8_path(diff_path), ignored);
    const std::optional<WavAudio> golden = read_wav(golden_path);
    const auto fail = [&](const std::string& cause) {
        std::printf("golden wav %s: %s\n", golden_path.c_str(), cause.c_str());
        if (write_wav(actual_path, actual)) {
            std::printf("  actual audio written to %s\n", actual_path.c_str());
        }
        return false;
    };
    if (!golden) {
        return fail("missing, or not a 32-bit float WAV file");
    }
    if (golden->sample_rate != actual.sample_rate ||
        golden->channel_count != actual.channel_count ||
        golden->samples.size() != actual.samples.size()) {
        return fail("golden has " + std::to_string(golden->sample_rate) + " Hz, " +
                    std::to_string(golden->channel_count) + " channels, " +
                    std::to_string(golden->frame_count()) + " frames; actual has " +
                    std::to_string(actual.sample_rate) + " Hz, " +
                    std::to_string(actual.channel_count) + " channels, " +
                    std::to_string(actual.frame_count()) + " frames");
    }
    WavAudio diff{
        .sample_rate = actual.sample_rate,
        .channel_count = actual.channel_count,
        .samples = std::vector<float>(actual.samples.size()),
    };
    std::size_t first_bad = actual.samples.size();
    std::size_t bad_count = 0;
    float largest = 0.0F;
    for (std::size_t i = 0; i < actual.samples.size(); ++i) {
        diff.samples[i] = actual.samples[i] - golden->samples[i];
        const float distance = std::fabs(diff.samples[i]);
        // A NaN on one side is always a difference.
        if (!(distance <= tolerance)) {
            first_bad = std::min(first_bad, i);
            ++bad_count;
            largest = std::isnan(distance) ? distance : std::max(largest, distance);
        }
    }
    if (bad_count == 0) {
        return true;
    }
    const std::size_t channels = actual.channel_count;
    constexpr std::size_t cause_size = 160;
    std::array<char, cause_size> cause{};
    std::snprintf(cause.data(), cause.size(),
                  "%zu samples differ by more than %g; first at frame %zu channel %zu; largest "
                  "difference %g",
                  bad_count, static_cast<double>(tolerance), first_bad / channels,
                  first_bad % channels, static_cast<double>(largest));
    fail(cause.data());
    if (write_wav(diff_path, diff)) {
        std::printf("  difference (actual minus golden) written to %s\n", diff_path.c_str());
    }
    return false;
}

} // namespace rakit::test
