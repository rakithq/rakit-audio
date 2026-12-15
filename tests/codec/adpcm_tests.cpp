// Tests of the WAV decoder module with IMA ADPCM files: file bytes in,
// samples out. The expected samples come from the IMA ADPCM decoder of
// ffmpeg (tests/golden/make_adpcm_fixtures.py).
#include "codec/wav.hpp"
#include "core/host_allocator.hpp"
#include "golden_audio.hpp"
#include "golden_wav.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

using rakit::audio::HostAllocator;
using rakit::audio::codec::decode_wav;
using rakit::audio::codec::DecodedSound;
using rakit::audio::codec::WavFailure;
using rakit::test::CountingAllocator;
using rakit::test::max_difference;
using rakit::test::WavAudio;

namespace {

constexpr rkau_memory_tag sound_tag = 3;

// Decodes the fixture input_NAME.wav with decode_wav and compares it with
// NAME_decoded.wav. IMA ADPCM decodes to 16-bit integers, so both decoders
// give the same values.
void check_decoded(std::string_view name) {
    CountingAllocator allocator;
    const std::string bytes = rakit::test::golden_bytes("input_" + std::string(name) + ".wav");
    const WavAudio wanted = rakit::test::golden_audio(std::string(name) + "_decoded.wav");
    REQUIRE(!bytes.empty());
    REQUIRE(wanted.frame_count() > 0);
    {
        const rkau_allocator callbacks = allocator.interface();
        const std::expected<DecodedSound, WavFailure> sound =
            decode_wav(bytes, HostAllocator(callbacks), sound_tag);
        REQUIRE(sound.has_value());
        CHECK(sound->channel_count() == wanted.channel_count);
        CHECK(sound->sample_rate() == wanted.sample_rate);
        CHECK(sound->frame_count() == wanted.frame_count());
        const std::vector<float> samples(
            sound->samples(), sound->samples() + (sound->frame_count() * sound->channel_count()));
        CHECK(max_difference(samples, wanted.samples) == 0.0F);
        CHECK(allocator.live_allocations(sound_tag) == 1);
    }
    CHECK(allocator.live_allocations() == 0);
    CHECK(allocator.errors() == 0);
}

// The offset of the chunk header with `id` in a WAV file.
std::size_t chunk_offset(const std::string& bytes, std::string_view chunk_id) {
    std::size_t offset = 12;
    while (offset + 8 <= bytes.size()) {
        if (std::string_view(bytes).substr(offset, 4) == chunk_id) {
            return offset;
        }
        const auto byte = [&bytes](std::size_t index) {
            return std::uint32_t{static_cast<unsigned char>(bytes[index])};
        };
        const std::uint32_t size =
            byte(offset + 4) | (byte(offset + 5) << 8U) | (byte(offset + 6) << 16U);
        offset += 8 + size + (size % 2);
    }
    return std::string::npos;
}

void set_u32(std::string& bytes, std::size_t offset, std::uint32_t value) {
    for (std::size_t index = 0; index < 4; ++index) {
        bytes[offset + index] = static_cast<char>((value >> (8U * index)) & 0xFFU);
    }
}

// The fixture with its data chunk cut to `data_size` bytes, and with no
// "fact" chunk when `fact` is false.
std::string cut_fixture(std::string_view name, std::uint32_t data_size, bool fact) {
    std::string bytes = rakit::test::golden_bytes("input_" + std::string(name) + ".wav");
    if (!fact) {
        bytes.replace(chunk_offset(bytes, "fact"), 4, "junk");
    }
    const std::size_t data = chunk_offset(bytes, "data");
    bytes.resize(data + 8 + data_size);
    set_u32(bytes, data + 4, data_size);
    set_u32(bytes, 4, static_cast<std::uint32_t>(bytes.size() - 8));
    return bytes;
}

std::vector<float> samples_of(const DecodedSound& sound) {
    return {sound.samples(), sound.samples() + (sound.frame_count() * sound.channel_count())};
}

} // namespace

TEST_CASE("adpcm decode gives the samples of ffmpeg, mono") {
    check_decoded("adpcm_tone_mono");
}

TEST_CASE("adpcm decode gives the samples of ffmpeg, stereo") {
    check_decoded("adpcm_chord_stereo");
}

TEST_CASE("adpcm decode with no fact chunk gives the frames of a part of a block at the end") {
    // Blocks of 256 bytes hold 505 frames. 100 bytes of a sixth block hold
    // its header frame and 24 groups of 8 frames.
    CountingAllocator allocator;
    const rkau_allocator callbacks = allocator.interface();
    const std::string bytes = cut_fixture("adpcm_tone_mono", (5 * 256) + 100, false);
    const std::expected<DecodedSound, WavFailure> sound =
        decode_wav(bytes, HostAllocator(callbacks), sound_tag);
    REQUIRE(sound.has_value());
    CHECK(sound->frame_count() == (5 * 505) + 1 + (24 * 8));
    const WavAudio wanted = rakit::test::golden_audio("adpcm_tone_mono_decoded.wav");
    const std::vector<float> first(wanted.samples.begin(),
                                   wanted.samples.begin() +
                                       static_cast<std::ptrdiff_t>(sound->frame_count()));
    CHECK(max_difference(samples_of(*sound), first) == 0.0F);

    // A part of a block that ends inside its header has no frames.
    const std::string header_only = cut_fixture("adpcm_tone_mono", (5 * 256) + 2, false);
    const std::expected<DecodedSound, WavFailure> cut =
        decode_wav(header_only, HostAllocator(callbacks), sound_tag);
    REQUIRE(cut.has_value());
    CHECK(cut->frame_count() == std::size_t{5} * 505);
}

namespace {

// A mono IMA ADPCM file of one block of 8 bytes: a header and 8 nibbles.
std::string one_block_file(std::string_view block) {
    std::string format;
    for (const std::uint32_t value : {0x11U, 1U}) {
        format += static_cast<char>(value);
        format += '\0';
    }
    format += std::string("\x40\x1F\x00\x00\x00\x10\x00\x00\x08\x00\x04\x00\x02\x00\x09\x00", 16);
    std::string bytes = "RIFF";
    bytes += std::string(4, '\0');
    bytes += "WAVEfmt ";
    bytes += std::string("\x14\x00\x00\x00", 4) + format;
    bytes += "data";
    bytes += std::string("\x08\x00\x00\x00", 4) + std::string(block);
    set_u32(bytes, 4, static_cast<std::uint32_t>(bytes.size() - 8));
    return bytes;
}

std::vector<float> decode_values(std::string_view block) {
    CountingAllocator allocator;
    const rkau_allocator callbacks = allocator.interface();
    const std::expected<DecodedSound, WavFailure> sound =
        decode_wav(one_block_file(block), HostAllocator(callbacks), sound_tag);
    return sound ? samples_of(*sound) : std::vector<float>();
}

std::vector<float> scaled(std::initializer_list<int> values) {
    std::vector<float> out;
    for (const int value : values) {
        out.push_back(static_cast<float>(value) / 32768.0F);
    }
    return out;
}

} // namespace

TEST_CASE("adpcm decode of hand-made blocks follows the IMA ADPCM steps and limits") {
    // The values come by hand from the step table of the IMA ADPCM standard.
    // First sample 32000, step index 88, nibbles (low nibble first) 7, 15,
    // 15, 0, 0, 0, 0, 0: the samples reach both limits.
    CHECK(decode_values(std::string_view("\x00\x7D\x58\x00\xF7\x0F\x00\x00", 8)) ==
          scaled({32000, 32767, -28669, -32768, -28673, -24949, -21564, -18487, -15689}));
    // First sample 0, step index 88, nibbles 1, 0, 0, 0, 0, 0, 0, 0: the
    // step index goes down by one for each nibble.
    CHECK(decode_values(std::string_view("\x00\x00\x58\x00\x01\x00\x00\x00", 8)) ==
          scaled({0, 12286, 16010, 19395, 22472, 25270, 27813, 30125, 32227}));
}

namespace {

// The message of a failed decode, or "ok".
std::string failure_of(const std::string& bytes) {
    CountingAllocator allocator;
    const rkau_allocator callbacks = allocator.interface();
    const std::expected<DecodedSound, WavFailure> sound =
        decode_wav(bytes, HostAllocator(callbacks), sound_tag);
    return sound ? "ok" : std::string(sound.error().message);
}

} // namespace

TEST_CASE("adpcm decode rejects a block with a step index above 88") {
    const std::string good = rakit::test::golden_bytes("input_adpcm_chord_stereo.wav");
    const std::size_t samples = chunk_offset(good, "data") + 8;
    // The step index of the right channel in the third block.
    std::string broken = good;
    broken[samples + (std::size_t{2} * 1024) + 4 + 2] = static_cast<char>(89);
    CHECK(failure_of(broken) == "a block of the IMA ADPCM samples has a step index above 88");
    std::string highest = good;
    highest[samples + (std::size_t{2} * 1024) + 4 + 2] = static_cast<char>(88);
    CHECK(failure_of(highest) == "ok");
    // A block after the last frame of the "fact" chunk is not used.
    std::string unused = cut_fixture("adpcm_tone_mono", 7 * 256, true);
    unused[chunk_offset(unused, "data") + 8 + (std::size_t{6} * 256) + 2] = static_cast<char>(200);
    CHECK(failure_of(unused) == "ok");
}

TEST_CASE("adpcm decode rejects a format chunk that does not agree with itself") {
    const std::string good = rakit::test::golden_bytes("input_adpcm_tone_mono.wav");
    const std::size_t format = chunk_offset(good, "fmt ") + 8;
    std::string bits = good;
    bits[format + 14] = 3;
    CHECK(failure_of(bits) == "the IMA ADPCM format chunk is not complete");
    std::string short_chunk = good;
    short_chunk[format - 4] = 18;
    CHECK(failure_of(short_chunk) == "the IMA ADPCM format chunk is not complete");
    std::string align = good;
    align[format + 12] = 2;
    CHECK(failure_of(align) == "the block align does not agree with the IMA ADPCM format");
    std::string tiny = good;
    tiny[format + 12] = 4;
    tiny[format + 13] = 0;
    CHECK(failure_of(tiny) == "the block align does not agree with the IMA ADPCM format");
    std::string frames = good;
    frames[format + 18] = 4;
    CHECK(failure_of(frames) == "the frames of a block do not agree with the block align");
    std::string three = good;
    three[format + 2] = 3;
    CHECK(failure_of(three) == "the sound must have 1 or 2 channels");
}
