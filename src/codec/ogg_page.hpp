// The pages of an Ogg file (RFC 3533), for the search of a place in a stream.
#pragma once

#include "codec/riff.hpp"
#include "codec/vorbis.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace rakit::audio::codec {

// The bytes of a page header before its segment table, and with the longest
// segment table.
constexpr std::size_t ogg_page_header_size = 27;
constexpr std::size_t max_ogg_page_header_size = 27 + 255;

struct OggPage {
    // The granule position of a page in which no packet ends.
    static constexpr std::int64_t no_position = -1;

    // For Vorbis: the frame in the middle of the last packet that ends in the
    // page (VorbisPacket::early_frames).
    std::int64_t position = no_position;
    std::uint32_t serial = 0;
    // The page starts in the middle of a packet.
    bool continued = false;
    // The page is the last one of the file.
    bool last = false;
};

// The page at the start of `bytes`, when they start with a page header. A
// position that no file can have is not one of a page, so the sums of
// positions fit.
[[nodiscard]] inline std::optional<OggPage> read_ogg_page(std::string_view bytes) noexcept {
    constexpr std::size_t version_offset = 4;
    constexpr std::size_t flags_offset = 5;
    constexpr std::size_t position_offset = 6;
    constexpr std::size_t serial_offset = 14;
    constexpr unsigned continued_flag = 1;
    constexpr unsigned last_flag = 4;
    constexpr unsigned half_bits = 32;
    if (bytes.size() < ogg_page_header_size || !is_ogg(bytes) || bytes[version_offset] != 0) {
        return std::nullopt;
    }
    const auto flags = static_cast<unsigned>(static_cast<unsigned char>(bytes[flags_offset]));
    const std::uint64_t position =
        read_u32(bytes, position_offset) |
        (std::uint64_t{read_u32(bytes, position_offset + 4)} << half_bits);
    // 2 to the power 53.
    constexpr std::int64_t largest = 9'007'199'254'740'992;
    const auto signed_position = static_cast<std::int64_t>(position);
    if (signed_position < OggPage::no_position || signed_position > largest) {
        return std::nullopt;
    }
    return OggPage{
        .position = signed_position,
        .serial = read_u32(bytes, serial_offset),
        .continued = (flags & continued_flag) != 0,
        .last = (flags & last_flag) != 0,
    };
}

// The bytes of the page at the start of `bytes`, with its header, or 0 when
// `bytes` do not have the whole page header.
[[nodiscard]] inline std::size_t ogg_page_size(std::string_view bytes) noexcept {
    if (!read_ogg_page(bytes)) {
        return 0;
    }
    const std::size_t segments = static_cast<unsigned char>(bytes[ogg_page_header_size - 1]);
    if (bytes.size() < ogg_page_header_size + segments) {
        return 0;
    }
    std::size_t size = ogg_page_header_size + segments;
    for (const char segment : bytes.substr(ogg_page_header_size, segments)) {
        size += static_cast<unsigned char>(segment);
    }
    return size;
}

} // namespace rakit::audio::codec
