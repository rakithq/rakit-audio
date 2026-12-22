// Tests of the Vorbis decoder module: file bytes in, samples out, in the
// ways that the three load modes use it. The expected samples come from the
// libvorbis decoder (tests/golden/make_vorbis_fixtures.py).
#include "codec/mdct.hpp"
#include "codec/vorbis.hpp"
#include "codec/vorbis_file.hpp"
#include "codec/vorbis_stb.h"
#include "codec/wav.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "golden_audio.hpp"
#include "golden_wav.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "simd/cpu.hpp"
#include "test_host.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using rakit::audio::Error;
using rakit::audio::HostAllocator;
using rakit::audio::codec::best_mdct;
using rakit::audio::codec::decode_vorbis;
using rakit::audio::codec::DecodedSound;
using rakit::audio::codec::find_mdct;
using rakit::audio::codec::VorbisDecoder;
using rakit::audio::codec::VorbisFailure;
using rakit::audio::codec::VorbisFile;
using rakit::audio::codec::VorbisPacket;
using rakit::audio::codec::VorbisReader;
using rakit::audio::codec::VorbisSetup;
using rakit::simd::InstructionSet;
using rakit::simd::vector_instructions;
using rakit::test::CountingAllocator;
using rakit::test::max_difference;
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
    const std::string bytes = rakit::test::golden_bytes("input_" + std::string(name) + ".ogg");
    const WavAudio wanted = rakit::test::golden_audio(std::string(name) + "_decoded.wav");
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
        const std::string bytes = rakit::test::golden_bytes("input_" + std::string(name) + ".ogg");
        const WavAudio wanted = rakit::test::golden_audio(std::string(name) + "_decoded.wav");
        const std::expected<VorbisDecoder, VorbisFailure> decoder =
            VorbisDecoder::open(memory.span(), bytes);
        REQUIRE(decoder.has_value());
        CHECK(decoder->channel_count() == wanted.channel_count);
        CHECK(decoder->sample_rate() == wanted.sample_rate);
        CHECK(decoder->header_size() > 0);
        CHECK(max_difference(decode_whole(*decoder, bytes), wanted.samples) <= tolerance);
    }
}

TEST_CASE("vorbis decoder with each inverse MDCT gives the samples of libvorbis") {
    // Null is the plain one of stb_vorbis.
    std::vector<const RakitAudioVorbisMdct*> versions = {nullptr};
    for (const InstructionSet instructions : vector_instructions) {
        versions.push_back(find_mdct(instructions));
    }
    for (const std::string_view name :
         {"vorbis_tone_mono", "vorbis_chord_stereo", "vorbis_loop_stereo"}) {
        const std::string bytes = rakit::test::golden_bytes("input_" + std::string(name) + ".ogg");
        const WavAudio wanted = rakit::test::golden_audio(std::string(name) + "_decoded.wav");
        for (const RakitAudioVorbisMdct* mdct : versions) {
            WorkMemory memory(default_memory);
            const std::expected<VorbisDecoder, VorbisFailure> decoder =
                VorbisDecoder::open(memory.span(), bytes, mdct);
            REQUIRE(decoder.has_value());
            CHECK(max_difference(decode_whole(*decoder, bytes), wanted.samples) <= tolerance);
        }
    }
}

TEST_CASE("vorbis decoder uses the inverse MDCT that it gets") {
    // One that gives silence.
    constexpr RakitAudioVorbisMdct silent = {
        .make_tables = [](int, float*, float*) {},
        .transform = [](const float*, const float*, float* samples, int size,
                        float*) { std::fill_n(samples, size, 0.0F); },
    };
    WorkMemory memory(default_memory);
    const std::string bytes = rakit::test::golden_bytes("input_vorbis_tone_mono.ogg");
    const std::expected<VorbisDecoder, VorbisFailure> decoder =
        VorbisDecoder::open(memory.span(), bytes, &silent);
    REQUIRE(decoder.has_value());
    const std::vector<float> samples = decode_whole(*decoder, bytes);
    CHECK(!samples.empty());
    CHECK(std::ranges::all_of(samples, [](float sample) { return sample == 0.0F; }));
}

TEST_CASE("vorbis decoder takes the best inverse MDCT when it gets none") {
    const std::string bytes = rakit::test::golden_bytes("input_vorbis_chord_stereo.ogg");
    const auto decode_with = [&bytes](auto... mdct) {
        WorkMemory memory(default_memory);
        const std::expected<VorbisDecoder, VorbisFailure> decoder =
            VorbisDecoder::open(memory.span(), bytes, mdct...);
        return decoder ? decode_whole(*decoder, bytes) : std::vector<float>();
    };
    const std::vector<float> samples = decode_with();
    REQUIRE(!samples.empty());
    CHECK(samples == decode_with(best_mdct()));
    // The last bits show which transform made the samples.
    const RakitAudioVorbisMdct* const plain = nullptr;
    CHECK((samples == decode_with(plain)) == (best_mdct() == plain));
}

TEST_CASE("vorbis decoder of the stream mode gives the samples of libvorbis in any block size") {
    const std::string bytes = rakit::test::golden_bytes("input_vorbis_chord_stereo.ogg");
    const WavAudio wanted = rakit::test::golden_audio("vorbis_chord_stereo_decoded.wav");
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
    const std::string bytes = rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg");
    const WavAudio wanted = rakit::test::golden_audio("vorbis_loop_stereo_decoded.wav");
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
    const std::string bytes = rakit::test::golden_bytes("input_vorbis_tone_mono.ogg");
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
    const std::string bytes = rakit::test::golden_bytes("input_vorbis_chord_stereo.ogg");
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
    CHECK(rakit::audio::codec::is_ogg(rakit::test::golden_bytes("input_vorbis_tone_mono.ogg")));
}

TEST_CASE("vorbis open rejects a file with three channels") {
    WorkMemory memory(default_memory);
    const std::expected<VorbisDecoder, VorbisFailure> decoder = VorbisDecoder::open(
        memory.span(), rakit::test::golden_bytes("input_vorbis_three_channels.ogg"));
    REQUIRE(!decoder.has_value());
    CHECK(decoder.error().message == "the sound must have 1 or 2 channels");
}

TEST_CASE("vorbis decode of a file with no audio gives a sound with no frames") {
    CountingAllocator allocator;
    WorkMemory memory(default_memory);
    const std::string bytes = rakit::test::golden_bytes("input_vorbis_tone_mono.ogg");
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
    const std::expected<DecodedSound, VorbisFailure> sound =
        decode_vorbis(rakit::test::golden_bytes("input_vorbis_tone_mono.ogg"), memory.span(),
                      HostAllocator(callbacks), sound_tag);
    REQUIRE(!sound.has_value());
    CHECK(sound.error().error == Error::out_of_memory);
}

namespace {

// Decodes `file` with `reader` from its next packet to the end.
std::vector<float> decode_rest(VorbisReader& reader, const VorbisFile& file) {
    std::vector<float> samples;
    for (;;) {
        const VorbisPacket packet = reader.next();
        if (packet.bytes_used == 0) {
            return samples;
        }
        append(samples, packet, file.channel_count());
    }
}

// The setup and the file of `bytes`, in memory from `allocator`.
struct OpenFile {
    OpenFile(std::string_view bytes, const HostAllocator& allocator) {
        WorkMemory work(default_memory);
        std::expected<VorbisSetup, VorbisFailure> made_setup =
            VorbisSetup::make(bytes, default_memory, allocator, sound_tag);
        REQUIRE(made_setup.has_value());
        setup = std::move(*made_setup);
        std::expected<VorbisFile, VorbisFailure> made_file =
            VorbisFile::open(bytes, setup, work.span(), allocator, sound_tag);
        REQUIRE(made_file.has_value());
        file = std::move(*made_file);
    }
    VorbisSetup setup;
    VorbisFile file;
};

constexpr std::array<std::string_view, 4> file_names = {
    "input_vorbis_tone_mono.ogg",
    "input_vorbis_chord_stereo.ogg",
    "input_vorbis_loop_stereo.ogg",
    "input_vorbis_sweep_mono.ogg",
};

} // namespace

TEST_CASE("vorbis reader with shared tables gives the same samples as a decoder of its own") {
    CountingAllocator counter;
    const rkau_allocator callbacks = counter.interface();
    const HostAllocator allocator(callbacks);
    for (const std::string_view name : file_names) {
        const std::string bytes = rakit::test::golden_bytes(name);
        WorkMemory memory(default_memory);
        const std::expected<VorbisDecoder, VorbisFailure> decoder =
            VorbisDecoder::open(memory.span(), bytes);
        REQUIRE(decoder.has_value());
        const std::vector<float> wanted = decode_whole(*decoder, bytes);

        const OpenFile open(bytes, allocator);
        CHECK(open.file.channel_count() == decoder->channel_count());
        CHECK(open.file.sample_rate() == decoder->sample_rate());
        CHECK(open.file.frame_count() * open.file.channel_count() == wanted.size());
        // Two readers in turns: one does not change what the other gives.
        WorkMemory first_memory(open.file.reader_memory_size());
        WorkMemory second_memory(open.file.reader_memory_size());
        VorbisReader first;
        VorbisReader second;
        first.start(open.file, first_memory.span());
        CHECK(first.next().bytes_used > 0);
        second.start(open.file, second_memory.span());
        CHECK(decode_rest(second, open.file) == wanted);
        first.seek(0);
        CHECK(decode_rest(first, open.file) == wanted);
    }
    CHECK(counter.live_allocations() == 0);
    CHECK(counter.errors() == 0);
}

TEST_CASE("vorbis reader needs much less memory than a decoder of its own") {
    CountingAllocator counter;
    const rkau_allocator callbacks = counter.interface();
    const OpenFile open(rakit::test::golden_bytes("input_vorbis_tone_mono.ogg"),
                        HostAllocator(callbacks));
    CHECK(open.file.reader_memory_size() > 0);
    CHECK(open.file.reader_memory_size() <= std::size_t{32} * 1024);
}

TEST_CASE("vorbis reader goes to any frame with the samples of a decode from the start") {
    CountingAllocator counter;
    const rkau_allocator callbacks = counter.interface();
    for (const std::string_view name : file_names) {
        const std::string bytes = rakit::test::golden_bytes(name);
        const OpenFile open(bytes, HostAllocator(callbacks));
        const std::uint32_t channels = open.file.channel_count();
        WorkMemory memory(open.file.reader_memory_size());
        VorbisReader reader;
        reader.start(open.file, memory.span());
        const std::vector<float> wanted = decode_rest(reader, open.file);
        const std::uint64_t frames = open.file.frame_count();
        for (std::uint64_t frame = 0; frame < frames; frame += 701) {
            reader.seek(frame);
            const std::vector<float> rest = decode_rest(reader, open.file);
            // The reader starts at the packet that has the frame.
            REQUIRE(rest.size() / channels >= frames - frame);
            CHECK(reader.seek(frame) == (rest.size() / channels) - (frames - frame));
            CHECK(std::equal(rest.rbegin(), rest.rend(), wanted.rbegin()));
        }
        reader.seek(frames - 1);
        CHECK(!decode_rest(reader, open.file).empty());
        reader.seek(frames);
        CHECK(decode_rest(reader, open.file).empty());
    }
}

TEST_CASE("vorbis setup fits each file with the same encoder settings, and no other file") {
    CountingAllocator counter;
    const rkau_allocator callbacks = counter.interface();
    const HostAllocator allocator(callbacks);
    const std::string sweep = rakit::test::golden_bytes("input_vorbis_sweep_mono.ogg");
    const OpenFile open(sweep, allocator);
    CHECK(open.setup.fits(sweep));
    // The same encoder, but another quality, and another channel count.
    CHECK(!open.setup.fits(rakit::test::golden_bytes("input_vorbis_tone_mono.ogg")));
    CHECK(!open.setup.fits(rakit::test::golden_bytes("input_vorbis_chord_stereo.ogg")));
    CHECK(!open.setup.fits(std::string_view(sweep).substr(0, 100)));
    CHECK(!open.setup.fits("OggS"));
    // Another sound with the same settings: the headers, then the audio from
    // the second page on.
    WorkMemory work(default_memory);
    const std::expected<VorbisDecoder, VorbisFailure> header =
        VorbisDecoder::open(work.span(), sweep);
    REQUIRE(header.has_value());
    const std::size_t second_page = sweep.find("OggS", header->header_size() + 1);
    REQUIRE(second_page != std::string::npos);
    const std::string other = sweep.substr(0, header->header_size()) + sweep.substr(second_page);
    const std::vector<float> wanted = decode_whole(*header, other);
    REQUIRE(!wanted.empty());
    CHECK(open.setup.fits(other));
    const std::expected<VorbisFile, VorbisFailure> file =
        VorbisFile::open(other, open.setup, work.span(), allocator, sound_tag);
    REQUIRE(file.has_value());
    WorkMemory memory(file->reader_memory_size());
    VorbisReader reader;
    reader.start(*file, memory.span());
    CHECK(decode_rest(reader, *file) == wanted);
}

TEST_CASE("vorbis setup and file report a failed allocation") {
    const std::string bytes = rakit::test::golden_bytes("input_vorbis_tone_mono.ogg");
    CountingAllocator counter;
    const rkau_allocator callbacks = counter.interface();
    const HostAllocator allocator(callbacks);
    counter.fail_after(0);
    const std::expected<VorbisSetup, VorbisFailure> setup =
        VorbisSetup::make(bytes, default_memory, allocator, sound_tag);
    REQUIRE(!setup.has_value());
    CHECK(setup.error().error == Error::out_of_memory);
    counter.fail_after(1);
    const std::expected<VorbisSetup, VorbisFailure> made =
        VorbisSetup::make(bytes, default_memory, allocator, sound_tag);
    REQUIRE(made.has_value());
    WorkMemory work(default_memory);
    const std::expected<VorbisFile, VorbisFailure> file =
        VorbisFile::open(bytes, *made, work.span(), allocator, sound_tag);
    REQUIRE(!file.has_value());
    CHECK(file.error().error == Error::out_of_memory);
}
