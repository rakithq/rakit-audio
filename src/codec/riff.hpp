// The RIFF container of WAV files: little-endian numbers and chunks.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace rakit::audio::codec {

// "RIFF", the size and "WAVE" at the start of a WAV file.
constexpr std::size_t riff_header_size = 12;
// The id and the size before the bytes of each chunk.
constexpr std::size_t chunk_header_size = 8;

[[nodiscard]] inline std::uint32_t read_u16(std::string_view bytes, std::size_t offset) noexcept {
    constexpr unsigned bits_per_byte = 8;
    return static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset])) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 1]))
            << bits_per_byte);
}

[[nodiscard]] inline std::uint32_t read_u32(std::string_view bytes, std::size_t offset) noexcept {
    constexpr unsigned half_bits = 16;
    return read_u16(bytes, offset) | (read_u16(bytes, offset + 2) << half_bits);
}

} // namespace rakit::audio::codec
