// The helpers of the tests of MP3 files: a play of a whole file, and changes of
// its bytes: its frames, and the tags around them.
#pragma once

#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "range_context.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rakit::test {

// The place of a frame of an MP3 file.
struct Mp3FramePlace {
    std::size_t offset = 0;
    std::size_t size = 0;
};

// The samples of one channel in a frame of MPEG 1.
constexpr std::size_t mp3_packet = 1152;

// The frames of an MP3 file of MPEG 1 with 48000 frames per second that starts
// with its first frame. The test computes the sizes from the tables of the
// standard, and not with the code of the library.
inline std::vector<Mp3FramePlace> mp3_frames(std::string_view bytes) {
    constexpr std::array<std::size_t, 15> bit_rates{
        0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320,
    };
    std::vector<Mp3FramePlace> frames;
    std::size_t offset = 0;
    while (offset + 4 <= bytes.size()) {
        const std::uint32_t rates = static_cast<unsigned char>(bytes[offset + 2]);
        const bool is_frame = bytes[offset] == '\xFF' && (rates & 0x0CU) == 0x04U;
        CHECK(is_frame);
        if (!is_frame) {
            break;
        }
        const std::size_t padding = (rates >> 1U) & 1U;
        const std::size_t size = (144 * bit_rates.at(rates >> 4U) / 48) + padding;
        frames.push_back(Mp3FramePlace{.offset = offset, .size = size});
        offset += size;
    }
    return frames;
}

// The file without its first frame, which tells the silence of the encoder.
inline std::string without_mp3_header(std::string_view bytes) {
    return std::string(bytes.substr(mp3_frames(bytes).at(0).size));
}

// All frames that the MP3 file `bytes` plays from its start, in stereo at 48
// kHz. The file loads with no warning.
inline std::vector<float> play_mp3(const std::string& bytes, std::string_view mode) {
    // More than the length of each test file.
    constexpr std::uint32_t frames = 96000;
    const RangeContext range("sound.mp3", bytes, "load = '" + std::string(mode) + "'");
    CHECK(range.ok());
    CHECK(range.host.diagnostics.text().empty());
    const rkau_instance instance = range.play_at(0.0);
    std::vector<float> samples(std::size_t{frames} * 2);
    rkau_context_render(range.context, samples.data(), frames);
    // The position at the end, before the next update, is the length.
    const double seconds = range.position(instance);
    samples.resize(static_cast<std::size_t>(std::lround(seconds * 48000.0)) * 2);
    range.update();
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
    return samples;
}

// The size of a tag in 4 bytes of 7 bits.
inline std::string id3v2_number(std::size_t size) {
    std::string bytes;
    for (const unsigned shift : {21U, 14U, 7U, 0U}) {
        bytes += static_cast<char>((size >> shift) & 0x7FU);
    }
    return bytes;
}

// An ID3v2 tag with a cover picture of `size` bytes, which look like frame
// headers in some places, as the bytes of a picture can. `told_size` is the size
// in the header of the tag.
inline std::string id3v2_tag(std::size_t size, std::size_t told_size) {
    std::string picture(size, '\x55');
    for (std::size_t index = 0; index + 4 < size; index += 997) {
        picture.replace(index, 4, "\xFF\xFB\x94\x64");
    }
    return std::string("ID3\x04\x00\x00", 6) + id3v2_number(told_size) + picture;
}
inline std::string id3v2_tag(std::size_t size) {
    return id3v2_tag(size, size);
}
// The same with a footer, whose size the header does not count.
inline std::string id3v2_tag_with_footer(std::size_t size) {
    std::string tag = id3v2_tag(size);
    tag[5] = '\x10';
    return tag + "3DI" + tag.substr(3, 7);
}

inline std::string id3v1_tag() {
    std::string tag = "TAGTest";
    tag.resize(128, ' ');
    return tag;
}

// An APE tag with a header and a footer, and `size` bytes between them.
inline std::string ape_tag(std::size_t size) {
    const auto mark = [size](char flags) {
        std::string bytes("APETAGEX\xD0\x07\x00\x00", 12);
        // The size has the footer and not the header.
        for (const unsigned shift : {0U, 8U, 16U, 24U}) {
            bytes += static_cast<char>(((size + 32) >> shift) & 0xFFU);
        }
        bytes += std::string("\x01\x00\x00\x00\x00\x00\x00", 7) + flags;
        bytes.resize(32, '\0');
        return bytes;
    };
    return mark('\xA0') + std::string(size, '\x33') + mark('\x80');
}

} // namespace rakit::test
