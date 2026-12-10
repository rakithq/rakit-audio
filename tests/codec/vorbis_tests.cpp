// Tests of the Vorbis decoder module: file bytes in, samples out, in the
// ways that the three load modes use it. The expected samples come from the
// libvorbis decoder (tests/golden/make_vorbis_fixtures.py).
#include "codec/vorbis.hpp"
#include "codec/wav.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "golden_wav.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using rakit::audio::Error;
using rakit::audio::HostAllocator;
using rakit::audio::codec::decode_vorbis;
using rakit::audio::codec::DecodedSound;
using rakit::audio::codec::VorbisDecoder;
using rakit::audio::codec::VorbisFailure;
using rakit::audio::codec::VorbisPacket;
using rakit::test::CountingAllocator;
using rakit::test::WavAudio;

namespace {

constexpr rkau_memory_tag sound_tag = 3;
// The tolerance against libvorbis: two float decoders differ by about 2e-7.
constexpr float tolerance = 1e-5F;

// Work memory with an alignment of 16, as the library gives it.
class WorkMemory {
  public:
    explicit WorkMemory(std::size_t size) : chunks_((size + 15) / 16), size_(size) {}
    [[nodiscard]] std::span<std::byte> span() noexcept {
        return {reinterpret_cast<std::byte*>(chunks_.data()), size_};
    }

  private:
    struct alignas(16) Chunk {
        std::array<std::byte, 16> bytes;
    };
    std::vector<Chunk> chunks_;
    std::size_t size_;
};

constexpr std::size_t default_memory = std::size_t{256} * 1024;

std::string fixture(std::string_view name) {
    const std::optional<std::string> bytes =
        rakit::test::read_file_bytes(std::string(RAKIT_AUDIO_GOLDEN_DIR) + "/" + std::string(name));
    return bytes.value_or(std::string());
}

WavAudio expected(std::string_view name) {
    return rakit::test::read_wav(std::string(RAKIT_AUDIO_GOLDEN_DIR) + "/" + std::string(name))
        .value_or(WavAudio{});
}

// The largest difference of two sample lists, or infinity for lists of two
// sizes.
float max_difference(const std::vector<float>& actual, const std::vector<float>& wanted) {
    if (actual.size() != wanted.size()) {
        return INFINITY;
    }
    float largest = 0.0F;
    for (std::size_t i = 0; i < actual.size(); ++i) {
        largest = std::max(largest, std::fabs(actual[i] - wanted[i]));
    }
    return largest;
}

void append(std::vector<float>& samples, const VorbisPacket& packet, std::uint32_t channels) {
    for (std::uint32_t frame = 0; frame < packet.frame_count; ++frame) {
        for (std::uint32_t channel = 0; channel < channels; ++channel) {
            samples.push_back(packet.channels[channel][frame]);
        }
    }
}

// Decodes the audio of `bytes` with a decoder that gets the whole file, as
// the compressed load mode does.
std::vector<float> decode_whole(const VorbisDecoder& decoder, std::string_view bytes) {
    std::vector<float> samples;
    std::size_t offset = decoder.header_size();
    while (offset < bytes.size()) {
        const VorbisPacket packet = decoder.decode(bytes.substr(offset));
        if (packet.bytes_used == 0) {
            break;
        }
        offset += packet.bytes_used;
        append(samples, packet, decoder.channel_count());
    }
    return samples;
}

// Decodes the audio of `bytes` in blocks of `block` bytes, as the stream
// load mode does: the decoder gets the bytes that it did not use, plus the
// next block when it needs more.
std::vector<float> decode_in_blocks(const VorbisDecoder& decoder, std::string_view bytes,
                                    std::size_t block) {
    std::vector<float> samples;
    std::string window;
    std::size_t next = decoder.header_size();
    for (;;) {
        const VorbisPacket packet = decoder.decode(window);
        if (packet.bytes_used == 0) {
            if (next >= bytes.size()) {
                break;
            }
            window += bytes.substr(next, block);
            next += block;
            continue;
        }
        window.erase(0, packet.bytes_used);
        append(samples, packet, decoder.channel_count());
    }
    return samples;
}

} // namespace

namespace {

// Decodes the fixture input_NAME.ogg with decode_vorbis and compares it with
// NAME_decoded.wav.
void check_decoded_mode(std::string_view name) {
    CountingAllocator allocator;
    WorkMemory memory(default_memory);
    const std::string bytes = fixture("input_" + std::string(name) + ".ogg");
    const WavAudio wanted = expected(std::string(name) + "_decoded.wav");
    REQUIRE(!bytes.empty());
    REQUIRE(wanted.frame_count() > 0);
    {
        const rkau_allocator callbacks = allocator.interface();
        const std::expected<DecodedSound, VorbisFailure> sound =
            decode_vorbis(bytes, memory.span(), HostAllocator(callbacks), sound_tag);
        REQUIRE(sound.has_value());
        CHECK(sound->channel_count() == wanted.channel_count);
        CHECK(sound->sample_rate() == wanted.sample_rate);
        CHECK(sound->frame_count() == wanted.frame_count());
        const std::vector<float> samples(
            sound->samples(), sound->samples() + (sound->frame_count() * sound->channel_count()));
        CHECK(max_difference(samples, wanted.samples) <= tolerance);
        CHECK(allocator.live_allocations(sound_tag) == 1);
    }
    CHECK(allocator.live_allocations() == 0);
    CHECK(allocator.errors() == 0);
}

} // namespace

TEST_CASE("vorbis decode of the decoded mode gives the samples of libvorbis") {
    check_decoded_mode("vorbis_tone_mono");
    check_decoded_mode("vorbis_chord_stereo");
}

TEST_CASE("vorbis decoder of the compressed mode gives the samples of libvorbis") {
    for (const std::string_view name : {"vorbis_tone_mono", "vorbis_chord_stereo"}) {
        WorkMemory memory(default_memory);
        const std::string bytes = fixture("input_" + std::string(name) + ".ogg");
        const WavAudio wanted = expected(std::string(name) + "_decoded.wav");
        const std::expected<VorbisDecoder, VorbisFailure> decoder =
            VorbisDecoder::open(memory.span(), bytes);
        REQUIRE(decoder.has_value());
        CHECK(decoder->channel_count() == wanted.channel_count);
        CHECK(decoder->sample_rate() == wanted.sample_rate);
        CHECK(decoder->header_size() > 0);
        CHECK(max_difference(decode_whole(*decoder, bytes), wanted.samples) <= tolerance);
    }
}

TEST_CASE("vorbis decoder of the stream mode gives the samples of libvorbis in any block size") {
    const std::string bytes = fixture("input_vorbis_chord_stereo.ogg");
    const WavAudio wanted = expected("vorbis_chord_stereo_decoded.wav");
    for (const std::size_t block : {std::size_t{1}, std::size_t{100}, std::size_t{4096}}) {
        WorkMemory memory(default_memory);
        const std::expected<VorbisDecoder, VorbisFailure> decoder =
            VorbisDecoder::open(memory.span(), bytes);
        REQUIRE(decoder.has_value());
        CHECK(max_difference(decode_in_blocks(*decoder, bytes, block), wanted.samples) <=
              tolerance);
    }
}

TEST_CASE("vorbis decoder after a restart gives the same samples again") {
    WorkMemory memory(default_memory);
    const std::string bytes = fixture("input_vorbis_loop_stereo.ogg");
    const WavAudio wanted = expected("vorbis_loop_stereo_decoded.wav");
    const std::expected<VorbisDecoder, VorbisFailure> decoder =
        VorbisDecoder::open(memory.span(), bytes);
    REQUIRE(decoder.has_value());
    CHECK(max_difference(decode_whole(*decoder, bytes), wanted.samples) <= tolerance);
    decoder->restart();
    CHECK(max_difference(decode_whole(*decoder, bytes), wanted.samples) <= tolerance);
    // Also a restart in the middle of the audio.
    decoder->restart();
    const VorbisPacket first =
        decoder->decode(std::string_view(bytes).substr(decoder->header_size()));
    CHECK(first.bytes_used > 0);
    decoder->restart();
    CHECK(max_difference(decode_whole(*decoder, bytes), wanted.samples) <= tolerance);
}

TEST_CASE("vorbis open needs all headers and says when the bytes end too soon") {
    WorkMemory memory(default_memory);
    const std::string bytes = fixture("input_vorbis_tone_mono.ogg");
    const std::expected<VorbisDecoder, VorbisFailure> whole =
        VorbisDecoder::open(memory.span(), bytes);
    REQUIRE(whole.has_value());
    const std::expected<VorbisDecoder, VorbisFailure> part = VorbisDecoder::open(
        memory.span(), std::string_view(bytes).substr(0, whole->header_size() - 1));
    REQUIRE(!part.has_value());
    CHECK(part.error().need_more_data);
    CHECK(part.error().error == Error::invalid_file);
    const std::expected<VorbisDecoder, VorbisFailure> exact =
        VorbisDecoder::open(memory.span(), std::string_view(bytes).substr(0, whole->header_size()));
    CHECK(exact.has_value());
}

TEST_CASE("vorbis open rejects a file that needs more decoder memory than it gets") {
    const std::string bytes = fixture("input_vorbis_chord_stereo.ogg");
    for (const std::size_t size : {std::size_t{0}, std::size_t{4096}, std::size_t{64} * 1024}) {
        WorkMemory memory(size);
        const std::expected<VorbisDecoder, VorbisFailure> decoder =
            VorbisDecoder::open(memory.span(), bytes);
        REQUIRE(!decoder.has_value());
        CHECK(!decoder.error().need_more_data);
        CHECK(decoder.error().message ==
              "the sound needs more decoder memory than decoder_memory_size gives");
    }
}

TEST_CASE("vorbis open rejects bytes that are not Ogg Vorbis") {
    WorkMemory memory(default_memory);
    const std::string wav(std::string_view("RIFF\x24\x00\x00\x00WAVEfmt ", 16));
    const std::expected<VorbisDecoder, VorbisFailure> decoder =
        VorbisDecoder::open(memory.span(), wav);
    REQUIRE(!decoder.has_value());
    CHECK(decoder.error().message == "the file is not a valid Ogg Vorbis file");
    CHECK(!rakit::audio::codec::is_ogg(wav));
    CHECK(rakit::audio::codec::is_ogg(fixture("input_vorbis_tone_mono.ogg")));
}

TEST_CASE("vorbis open rejects a file with three channels") {
    WorkMemory memory(default_memory);
    const std::expected<VorbisDecoder, VorbisFailure> decoder =
        VorbisDecoder::open(memory.span(), fixture("input_vorbis_three_channels.ogg"));
    REQUIRE(!decoder.has_value());
    CHECK(decoder.error().message == "the sound must have 1 or 2 channels");
}

TEST_CASE("vorbis decode of a file with no audio gives a sound with no frames") {
    CountingAllocator allocator;
    WorkMemory memory(default_memory);
    const std::string bytes = fixture("input_vorbis_tone_mono.ogg");
    WorkMemory probe(default_memory);
    const std::expected<VorbisDecoder, VorbisFailure> decoder =
        VorbisDecoder::open(probe.span(), bytes);
    REQUIRE(decoder.has_value());
    {
        const rkau_allocator callbacks = allocator.interface();
        const std::expected<DecodedSound, VorbisFailure> sound =
            decode_vorbis(std::string_view(bytes).substr(0, decoder->header_size()), memory.span(),
                          HostAllocator(callbacks), sound_tag);
        REQUIRE(sound.has_value());
        CHECK(sound->frame_count() == 0);
    }
    CHECK(allocator.live_allocations() == 0);
}

TEST_CASE("vorbis decode reports a failed allocation of the samples") {
    CountingAllocator allocator;
    allocator.fail_after(0);
    WorkMemory memory(default_memory);
    const rkau_allocator callbacks = allocator.interface();
    const std::expected<DecodedSound, VorbisFailure> sound = decode_vorbis(
        fixture("input_vorbis_tone_mono.ogg"), memory.span(), HostAllocator(callbacks), sound_tag);
    REQUIRE(!sound.has_value());
    CHECK(sound.error().error == Error::out_of_memory);
}
