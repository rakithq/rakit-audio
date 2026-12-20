// Makes the bytes of WAV files for tests, so that tests need no binary
// fixtures.
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <numbers>
#include <string>
#include <vector>

namespace rakit::test {

// How a test WAV file stores its samples.
enum class WavEncoding : std::uint8_t {
    pcm16,
    pcm24,
    float32,
};

struct WavSpec {
    WavEncoding encoding = WavEncoding::pcm16;
    std::uint32_t channel_count = 1;
    std::uint32_t sample_rate = 48000;
    // Write WAVE_FORMAT_EXTENSIBLE in place of the plain format code.
    bool extensible = false;
    // Add a "LIST" chunk with an odd size before the data chunk.
    bool extra_chunk = false;
};

inline void append_u16(std::string& bytes, std::uint32_t value) {
    bytes += static_cast<char>(value & 0xFFU);
    bytes += static_cast<char>((value >> 8U) & 0xFFU);
}

inline void append_u32(std::string& bytes, std::uint32_t value) {
    append_u16(bytes, value & 0xFFFFU);
    append_u16(bytes, value >> 16U);
}

// Sets the RIFF size of a WAV file to its byte count, after a test added or
// removed chunks.
inline void set_riff_size(std::string& bytes) {
    const auto size = static_cast<std::uint32_t>(bytes.size() - 8);
    for (std::size_t index = 0; index < 4; ++index) {
        bytes[4 + index] = static_cast<char>((size >> (8U * index)) & 0xFFU);
    }
}

// The integer that a PCM file stores for `value` in [-1, 1].
inline std::int32_t quantize(double value, std::uint32_t bits) {
    const double scale = bits == 16 ? 32768.0 : 8388608.0;
    const double scaled = std::round(value * scale);
    return static_cast<std::int32_t>(std::fmin(std::fmax(scaled, -scale), scale - 1.0));
}

inline std::uint32_t bits_of(WavEncoding encoding) {
    switch (encoding) {
    case WavEncoding::pcm16:
        return 16;
    case WavEncoding::pcm24:
        return 24;
    case WavEncoding::float32:
        return 32;
    }
    return 0;
}

// The bytes of a WAV file with interleaved `samples`.
inline std::string make_wav(const WavSpec& spec, const std::vector<double>& samples) {
    const std::uint32_t bits = bits_of(spec.encoding);
    const std::uint32_t code = spec.encoding == WavEncoding::float32 ? 3 : 1;
    const std::uint32_t block_align = spec.channel_count * bits / 8;
    std::string format;
    append_u16(format, spec.extensible ? 0xFFFE : code);
    append_u16(format, spec.channel_count);
    append_u32(format, spec.sample_rate);
    append_u32(format, spec.sample_rate * block_align);
    append_u16(format, block_align);
    append_u16(format, bits);
    if (spec.extensible) {
        append_u16(format, 22);
        append_u16(format, bits);
        append_u32(format, spec.channel_count == 1 ? 0x4 : 0x3);
        append_u16(format, code);
        format.append("\x00\x00\x00\x00\x10\x00\x80\x00\x00\xAA\x00\x38\x9B\x71", 14);
    }
    std::string data;
    for (const double sample : samples) {
        if (spec.encoding == WavEncoding::float32) {
            const auto value = static_cast<float>(sample);
            std::uint32_t raw = 0;
            std::memcpy(&raw, &value, sizeof(raw));
            append_u32(data, raw);
        } else {
            const auto value = static_cast<std::uint32_t>(quantize(sample, bits));
            append_u16(data, value & 0xFFFFU);
            if (bits == 24) {
                data += static_cast<char>((value >> 16U) & 0xFFU);
            }
        }
    }
    std::string chunks = "fmt ";
    append_u32(chunks, static_cast<std::uint32_t>(format.size()));
    chunks += format;
    if (spec.extra_chunk) {
        chunks += "LIST";
        append_u32(chunks, 3);
        chunks += "abc";
        chunks += '\0';
    }
    chunks += "data";
    append_u32(chunks, static_cast<std::uint32_t>(data.size()));
    chunks += data;
    std::string bytes = "RIFF";
    append_u32(bytes, static_cast<std::uint32_t>(4 + chunks.size()));
    bytes += "WAVE";
    bytes += chunks;
    return bytes;
}

// A sine wave of `frames` frames at `frequency` Hz with `amplitude`, the
// same in each channel.
inline std::vector<double> sine(std::size_t frames, std::uint32_t channels, double frequency,
                                double amplitude, std::uint32_t sample_rate = 48000) {
    std::vector<double> samples;
    samples.reserve(frames * channels);
    for (std::size_t frame = 0; frame < frames; ++frame) {
        const double value =
            amplitude * std::sin(2.0 * std::numbers::pi * frequency * static_cast<double>(frame) /
                                 static_cast<double>(sample_rate));
        for (std::uint32_t channel = 0; channel < channels; ++channel) {
            samples.push_back(value);
        }
    }
    return samples;
}

} // namespace rakit::test
