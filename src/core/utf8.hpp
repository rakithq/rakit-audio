#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace rakit::audio {

// UTF-8 (RFC 3629): a code point is a lead byte and 0 to 3 continuation
// bytes. Each continuation byte holds 6 bits of the code point.
constexpr std::uint32_t utf8_continuation_bits = 6;
constexpr std::uint32_t utf8_continuation_tag = 0x80U;
constexpr std::uint32_t utf8_continuation_payload = 0x3FU;
constexpr std::uint32_t utf8_continuation_tag_mask = 0xC0U;

// The largest code point and the UTF-16 surrogates, which are not characters.
constexpr char32_t max_code_point = 0x10FFFF;
constexpr char32_t first_surrogate = 0xD800;
constexpr char32_t last_surrogate = 0xDFFF;

inline bool is_utf8_continuation_byte(char character) noexcept {
    return (static_cast<unsigned char>(character) & utf8_continuation_tag_mask) ==
           utf8_continuation_tag;
}

// The length of the UTF-8 form that starts at `offset`: the lead byte and the
// continuation bytes after it.
inline std::size_t utf8_form_length(std::string_view text, std::size_t offset) noexcept {
    std::size_t end = offset + 1;
    while (end < text.size() && is_utf8_continuation_byte(text[end])) {
        ++end;
    }
    return end - offset;
}

// The code point of the UTF-8 form at `offset` of valid UTF-8 text.
inline char32_t decode_utf8(std::string_view text, std::size_t offset) noexcept {
    constexpr std::uint32_t two_byte_payload = 0x1FU;
    constexpr std::uint32_t three_byte_payload = 0x0FU;
    constexpr std::uint32_t four_byte_payload = 0x07U;
    const std::size_t length = utf8_form_length(text, offset);
    const auto lead = static_cast<unsigned char>(text[offset]);
    std::uint32_t code_point = lead;
    if (length == 2) {
        code_point = lead & two_byte_payload;
    } else if (length == 3) {
        code_point = lead & three_byte_payload;
    } else if (length >= 4) {
        code_point = lead & four_byte_payload;
    }
    for (std::size_t index = offset + 1; index < offset + length; ++index) {
        code_point = (code_point << utf8_continuation_bits) |
                     (static_cast<unsigned char>(text[index]) & utf8_continuation_payload);
    }
    return code_point;
}

// Gives each byte of the UTF-8 form of `code_point` to `store`, in order.
template <class Store> void encode_utf8(char32_t code_point, Store store) noexcept {
    // The first code point that needs 2, 3 or 4 bytes, and the tag of the
    // lead byte for each length.
    constexpr char32_t two_byte_start = 0x80;
    constexpr char32_t three_byte_start = 0x800;
    constexpr char32_t four_byte_start = 0x10000;
    constexpr std::uint32_t two_byte_tag = 0xC0U;
    constexpr std::uint32_t three_byte_tag = 0xE0U;
    constexpr std::uint32_t four_byte_tag = 0xF0U;
    if (code_point < two_byte_start) {
        store(static_cast<char>(code_point));
        return;
    }
    std::uint32_t continuation_count = 3;
    std::uint32_t lead_tag = four_byte_tag;
    if (code_point < three_byte_start) {
        continuation_count = 1;
        lead_tag = two_byte_tag;
    } else if (code_point < four_byte_start) {
        continuation_count = 2;
        lead_tag = three_byte_tag;
    }
    store(static_cast<char>(lead_tag |
                            (code_point >> (utf8_continuation_bits * continuation_count))));
    while (continuation_count > 0) {
        --continuation_count;
        const std::uint32_t bits = code_point >> (utf8_continuation_bits * continuation_count);
        store(static_cast<char>(utf8_continuation_tag | (bits & utf8_continuation_payload)));
    }
}

// The offset of the first byte of `text` that does not start a valid UTF-8
// form, or npos when all of `text` is valid. A valid form is the shortest one
// for its code point, and is not a UTF-16 surrogate or above U+10FFFF.
inline std::size_t first_invalid_utf8(std::string_view text) noexcept {
    constexpr unsigned char two_byte_lead = 0xC2;
    constexpr unsigned char three_byte_lead = 0xE0;
    constexpr unsigned char four_byte_lead = 0xF0;
    constexpr unsigned char past_last_lead = 0xF5;
    constexpr unsigned char ascii_limit = 0x80;
    constexpr char32_t three_byte_start = 0x800;
    constexpr char32_t four_byte_start = 0x10000;
    // The bits of the code point in a lead byte of 2, 3 and 4 bytes.
    constexpr unsigned two_byte_payload = 0x1FU;
    constexpr unsigned three_byte_payload = 0x0FU;
    constexpr unsigned four_byte_payload = 0x07U;
    std::size_t offset = 0;
    while (offset < text.size()) {
        const auto lead = static_cast<unsigned char>(text[offset]);
        std::size_t length = 1;
        char32_t code_point = lead;
        char32_t minimum = 0;
        if (lead < ascii_limit) {
            ++offset;
            continue;
        }
        if (lead >= two_byte_lead && lead < three_byte_lead) {
            length = 2;
            code_point = lead & two_byte_payload;
            minimum = ascii_limit;
        } else if (lead >= three_byte_lead && lead < four_byte_lead) {
            length = 3;
            code_point = lead & three_byte_payload;
            minimum = three_byte_start;
        } else if (lead >= four_byte_lead && lead < past_last_lead) {
            length = 4;
            code_point = lead & four_byte_payload;
            minimum = four_byte_start;
        } else {
            return offset;
        }
        if (offset + length > text.size()) {
            return offset;
        }
        for (std::size_t index = 1; index < length; ++index) {
            const char byte = text[offset + index];
            if (!is_utf8_continuation_byte(byte)) {
                return offset;
            }
            code_point = (code_point << utf8_continuation_bits) |
                         (static_cast<unsigned char>(byte) & utf8_continuation_payload);
        }
        if (code_point < minimum || code_point > max_code_point ||
            (code_point >= first_surrogate && code_point <= last_surrogate)) {
            return offset;
        }
        offset += length;
    }
    return std::string_view::npos;
}

} // namespace rakit::audio
