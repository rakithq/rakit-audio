// Tests of the WAV decoder module: file bytes in, samples out.
#include "codec/wav.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"
#include "wav_bytes.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using rakit::audio::Error;
using rakit::audio::HostAllocator;
using rakit::audio::codec::decode_wav;
using rakit::audio::codec::DecodedSound;
using rakit::audio::codec::WavFailure;
using rakit::test::CountingAllocator;
using rakit::test::make_wav;
using rakit::test::WavEncoding;
using rakit::test::WavSpec;

namespace {

using Floats = std::vector<float>;

constexpr rkau_memory_tag sound_tag = 3;

std::expected<DecodedSound, WavFailure> decode(CountingAllocator& allocator,
                                               std::string_view bytes) {
    const rkau_allocator callbacks = allocator.interface();
    return decode_wav(bytes, HostAllocator(callbacks), sound_tag);
}

// The message of a failed decode, or "ok".
std::string failure_of(std::string_view bytes) {
    CountingAllocator allocator;
    const auto sound = decode(allocator, bytes);
    return sound ? "ok" : std::string(sound.error().message);
}

std::vector<float> samples_of(const DecodedSound& sound) {
    return {sound.samples(), sound.samples() + (sound.frame_count() * sound.channel_count())};
}

// Sets the 16-bit field at `offset` of `bytes`.
void set_u16(std::string& bytes, std::size_t offset, std::uint32_t value) {
    bytes[offset] = static_cast<char>(value & 0xFFU);
    bytes[offset + 1] = static_cast<char>((value >> 8U) & 0xFFU);
}

// Offsets in a file from make_wav: the fields of the "fmt " chunk.
constexpr std::size_t format_code_offset = 20;
constexpr std::size_t channels_offset = 22;
constexpr std::size_t block_align_offset = 32;
constexpr std::size_t bits_offset = 34;

} // namespace

TEST_CASE("wav decodes 16-bit PCM mono to exact float samples") {
    CountingAllocator allocator;
    const auto sound =
        decode(allocator, make_wav(WavSpec(), {0.0, 0.5, -0.5, -1.0, 32767.0 / 32768.0}));
    REQUIRE(sound);
    CHECK(sound->sample_rate() == 48000);
    CHECK(sound->channel_count() == 1);
    CHECK(sound->frame_count() == 5);
    CHECK(samples_of(*sound) == Floats({0.0F, 0.5F, -0.5F, -1.0F, 32767.0F / 32768.0F}));
    CHECK(allocator.live_allocations(sound_tag) == 1);
}

TEST_CASE("wav decodes 24-bit PCM stereo, also negative values") {
    CountingAllocator allocator;
    const WavSpec spec{.encoding = WavEncoding::pcm24, .channel_count = 2, .sample_rate = 44100};
    const auto sound = decode(allocator, make_wav(spec, {0.25, -0.25, -1.0, 1.0 / 8388608.0}));
    REQUIRE(sound);
    CHECK(sound->sample_rate() == 44100);
    CHECK(sound->channel_count() == 2);
    CHECK(sound->frame_count() == 2);
    CHECK(samples_of(*sound) == Floats({0.25F, -0.25F, -1.0F, 1.0F / 8388608.0F}));
}

TEST_CASE("wav decodes 32-bit float and makes samples that are not finite 0") {
    CountingAllocator allocator;
    const WavSpec spec{.encoding = WavEncoding::float32};
    const auto sound =
        decode(allocator, make_wav(spec, {
                                             0.125,
                                             -2.0,
                                             1e9,
                                             std::numeric_limits<double>::infinity(),
                                             std::numeric_limits<double>::quiet_NaN(),
                                         }));
    REQUIRE(sound);
    CHECK(samples_of(*sound) == Floats({0.125F, -2.0F, 65536.0F, 0.0F, 0.0F}));
}

TEST_CASE("a copy of decoded samples makes each unsafe sample safe, and keeps the others") {
    const float infinity = std::numeric_limits<float>::infinity();
    const Floats from({
        0.5F,
        infinity,
        -infinity,
        std::numeric_limits<float>::quiet_NaN(),
        1e9F,
        -1e9F,
        65536.0F,
        -2.0F,
    });
    Floats copied(from.size());
    rakit::audio::codec::copy_safe_samples(from.data(), from.size(), copied.data());
    CHECK(copied == Floats({0.5F, 0.0F, 0.0F, 0.0F, 65536.0F, -65536.0F, 65536.0F, -2.0F}));
}

TEST_CASE("wav limits float samples, so that two voices of a broken file stay finite") {
    CountingAllocator allocator;
    const auto sound = decode(allocator, make_wav(WavSpec{.encoding = WavEncoding::float32},
                                                  {3.0e38, -3.0e38, 65536.0, -1e6}));
    REQUIRE(sound);
    CHECK(samples_of(*sound) == Floats({65536.0F, -65536.0F, 65536.0F, -65536.0F}));
}

TEST_CASE("wav decodes WAVE_FORMAT_EXTENSIBLE and skips other chunks") {
    CountingAllocator allocator;
    const WavSpec spec{
        .encoding = WavEncoding::float32,
        .channel_count = 2,
        .extensible = true,
        .extra_chunk = true,
    };
    const auto sound = decode(allocator, make_wav(spec, {0.5, -0.5}));
    REQUIRE(sound);
    CHECK(samples_of(*sound) == Floats({0.5F, -0.5F}));
    const WavSpec pcm{.encoding = WavEncoding::pcm16, .extensible = true};
    const auto pcm_sound = decode(allocator, make_wav(pcm, {0.5}));
    REQUIRE(pcm_sound);
    CHECK(samples_of(*pcm_sound) == Floats({0.5F}));
}

TEST_CASE("wav gives the whole frames that a short data chunk has") {
    CountingAllocator allocator;
    std::string bytes = make_wav(WavSpec{.channel_count = 2}, {0.5, 0.5, 0.25, 0.25});
    bytes.resize(bytes.size() - 1);
    const auto sound = decode(allocator, bytes);
    REQUIRE(sound);
    CHECK(sound->frame_count() == 1);
    CHECK(samples_of(*sound) == Floats({0.5F, 0.5F}));
}

TEST_CASE("wav accepts a data chunk with no frames") {
    CountingAllocator allocator;
    const auto sound = decode(allocator, make_wav(WavSpec(), {}));
    REQUIRE(sound);
    CHECK(sound->frame_count() == 0);
    CHECK(allocator.live_allocations() == 0);
}

TEST_CASE("wav rejects files that it cannot decode, with the cause") {
    CHECK(failure_of("") == "the file is not a WAV file");
    CHECK(failure_of("RIFF\x04\x00\x00\x00WAVX") == "the file is not a WAV file");
    CHECK(failure_of(std::string("RIFF\x04\x00\x00\x00WAVE", 12)) == "the file has no data chunk");
    const std::string no_format = std::string("RIFF\x0C\x00\x00\x00WAVEdata\x00\x00\x00\x00", 20);
    CHECK(failure_of(no_format) == "the file has no format chunk");

    const std::string good = make_wav(WavSpec(), {0.5});
    // Microsoft ADPCM.
    std::string adpcm = good;
    set_u16(adpcm, format_code_offset, 0x2);
    CHECK(failure_of(adpcm) ==
          "the sample format is not 16-bit or 24-bit PCM, 32-bit float or IMA ADPCM");
    std::string eight_bit = good;
    set_u16(eight_bit, bits_offset, 8);
    set_u16(eight_bit, block_align_offset, 1);
    CHECK(failure_of(eight_bit) ==
          "the sample format is not 16-bit or 24-bit PCM, 32-bit float or IMA ADPCM");
    std::string surround = make_wav(WavSpec(), {0.5, 0.5, 0.5, 0.5, 0.5, 0.5});
    set_u16(surround, channels_offset, 6);
    set_u16(surround, block_align_offset, 12);
    CHECK(failure_of(surround) == "the sound must have 1 or 2 channels");
    CHECK(failure_of(make_wav(WavSpec{.sample_rate = 999}, {0.5})) ==
          "the sample rate is not from 1000 to 384000");
    CHECK(failure_of(make_wav(WavSpec{.sample_rate = 384001}, {0.5})) ==
          "the sample rate is not from 1000 to 384000");
    CHECK(failure_of(make_wav(WavSpec{.sample_rate = 1000}, {0.5})) == "ok");
    CHECK(failure_of(make_wav(WavSpec{.sample_rate = 384000}, {0.5})) == "ok");
    std::string bad_align = good;
    set_u16(bad_align, block_align_offset, 4);
    CHECK(failure_of(bad_align) == "the block align does not agree with the sample format");
    std::string short_format = good;
    short_format[16] = 14;
    CHECK(failure_of(short_format) == "the format chunk is too short");
    std::string bad_guid = make_wav(WavSpec{.extensible = true}, {0.5});
    bad_guid[46] = 'x';
    CHECK(failure_of(bad_guid) == "the sample format is not PCM or float");
}

TEST_CASE("wav gives out of memory for the samples and leaks nothing") {
    CountingAllocator allocator;
    allocator.fail_after(0);
    const auto sound = decode(allocator, make_wav(WavSpec(), {0.5}));
    REQUIRE(!sound);
    CHECK(sound.error().error == Error::out_of_memory);
    CHECK(allocator.live_allocations() == 0);
}

TEST_CASE("wav releases the samples with the sound, also after a move") {
    CountingAllocator allocator;
    {
        auto sound = decode(allocator, make_wav(WavSpec(), {0.5, 0.25}));
        REQUIRE(sound);
        DecodedSound moved = std::move(*sound);
        CHECK(moved.frame_count() == 2);
        DecodedSound assigned;
        assigned = std::move(moved);
        CHECK(assigned.frame_count() == 2);
        CHECK(allocator.live_allocations() == 1);
    }
    CHECK(allocator.live_allocations() == 0);
    CHECK(allocator.errors() == 0);
}

TEST_CASE("wav layout gives the format and the place of the samples") {
    const WavSpec spec{.encoding = WavEncoding::pcm24, .channel_count = 2, .extra_chunk = true};
    const std::string bytes = make_wav(spec, {0.5, -0.5, 0.25, -0.25});
    const auto layout = rakit::audio::codec::read_wav_layout(bytes, bytes.size());
    REQUIRE(layout);
    CHECK(layout->format.channel_count == 2);
    CHECK(layout->format.block_align == 6);
    CHECK(layout->data_size == 12);
    CHECK(layout->data_offset == bytes.size() - 12);
    CHECK(rakit::audio::codec::wav_sample(bytes.data() + layout->data_offset + 3, layout->format) ==
          -0.5F);
}

TEST_CASE("wav layout of the start of a file asks for more bytes until the samples start") {
    const WavSpec spec{.channel_count = 2, .extra_chunk = true};
    const std::string bytes = make_wav(spec, {0.5, -0.5});
    const auto whole = rakit::audio::codec::read_wav_layout(bytes, bytes.size());
    REQUIRE(whole);
    for (std::size_t size = 0; size < whole->data_offset; ++size) {
        const auto part = rakit::audio::codec::read_wav_layout(
            std::string_view(bytes).substr(0, size), bytes.size());
        REQUIRE(!part);
        CHECK(part.error().need_more_data);
    }
    const auto exact = rakit::audio::codec::read_wav_layout(
        std::string_view(bytes).substr(0, whole->data_offset), bytes.size());
    CHECK(exact.has_value());
    // A file that is not WAV needs no more bytes to say so.
    const auto other = rakit::audio::codec::read_wav_layout("OggS and more bytes", 1000);
    REQUIRE(!other);
    CHECK(!other.error().need_more_data);
}
