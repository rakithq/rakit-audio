// Tests of start positions and loop points of streams of WAV files and of
// decoder plug-ins, through the C API. The Ogg Vorbis streams are in
// vorbis_range_tests.cpp.
#include "byte_decoder.hpp"
#include "golden_audio.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "range_context.hpp"
#include "test_host.hpp"
#include "wav_chunks.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

using rakit::test::adpcm_wav;
using rakit::test::byte_file;
using rakit::test::ByteDecoder;
using rakit::test::check_loop;
using rakit::test::check_starts;
using rakit::test::loop_chunk;
using rakit::test::loop_settings;
using rakit::test::MemoryStreams;
using rakit::test::no_change;
using rakit::test::PlayedLoop;
using rakit::test::ramp_wav;
using rakit::test::RangeContext;
using rakit::test::small_blocks;
using rakit::test::wav_chunk;
using rakit::test::with_chunks;

namespace {

constexpr double rate = 48000.0;

} // namespace

TEST_CASE("start position: a WAV stream starts at the exact frame") {
    const std::vector<std::size_t> starts{1, 2, 4000, 24000, 47999};
    check_starts(RangeContext("ramp.wav", ramp_wav(48000), "load = 'stream'"), starts, 48000);
    RangeContext small("ramp.wav", ramp_wav(48000), "load = 'stream'", small_blocks, no_change);
    small.host.streams.set_mode(MemoryStreams::Mode::deferred);
    check_starts(small, starts, 48000);
}

TEST_CASE("start position: an IMA ADPCM stream starts at the exact frame") {
    const std::string bytes = rakit::test::golden_bytes("input_adpcm_loop_stereo.wav");
    RangeContext small("line.wav", bytes, "load = 'stream'", small_blocks, no_change);
    small.host.streams.set_mode(MemoryStreams::Mode::deferred);
    check_starts(small, {1, 1000, 1017, 1018, 2035, 5999}, 6000);
    check_starts(RangeContext("line.wav", bytes, "load = 'stream'"), {1, 1017, 5000}, 6000);
}

TEST_CASE("start position: a stream after its end ends") {
    const RangeContext range("ramp.wav", ramp_wav(4800), "load = 'stream'");
    REQUIRE(range.ok());
    for (const double seconds : {0.1, 5.0, 1e300}) {
        CHECK(range.state(range.play_at(seconds)) == RKAU_INSTANCE_STATE_ENDED);
    }
}

TEST_CASE("start position: a stream has the position of the play before it starts") {
    RangeContext range("ramp.wav", ramp_wav(48000), "load = 'stream'");
    REQUIRE(range.ok());
    range.host.streams.set_mode(MemoryStreams::Mode::deferred);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play_at(range.context, range.event(), 0.5, &instance) == RKAU_OK);
    rkau_context_update(range.context, 0.0F);
    CHECK(range.position(instance) == 0.5);
    range.settle();
    static_cast<void>(range.render(4800));
    CHECK(range.position(instance) == 0.6);
}

TEST_CASE("start position: a stream that stops while it opens at a position closes") {
    RangeContext range("ramp.wav", ramp_wav(48000), "load = 'stream'", small_blocks, no_change);
    REQUIRE(range.ok());
    range.host.streams.set_mode(MemoryStreams::Mode::deferred);
    for (int updates = 0; updates < 8; ++updates) {
        rkau_instance instance = 0;
        REQUIRE(rkau_event_play_at(range.context, range.event(), 0.5, &instance) == RKAU_OK);
        for (int count = 0; count < updates; ++count) {
            range.update();
        }
        REQUIRE(rkau_instance_stop(range.context, instance, 0.0F) == RKAU_OK);
        range.settle();
        static_cast<void>(range.render(1));
        CHECK(range.host.streams.open_streams() == 0);
    }
}

TEST_CASE("loop points: a WAV stream plays its intro once and then its loop") {
    for (const PlayedLoop& loop : {
             PlayedLoop{.start = 6000, .end = 30000},
             PlayedLoop{.start = 0, .end = 12000},
             PlayedLoop{.start = 24000, .end = 48000},
         }) {
        check_loop(RangeContext("ramp.wav", ramp_wav(48000), loop_settings("stream", loop)), loop,
                   48000);
        RangeContext small("ramp.wav", ramp_wav(48000), loop_settings("stream", loop), small_blocks,
                           no_change);
        small.host.streams.set_mode(MemoryStreams::Mode::deferred);
        check_loop(small, loop, 48000);
    }
}

TEST_CASE("loop points: an IMA ADPCM stream loops at the exact frames") {
    // The loop starts and ends in the middle of blocks. At 48 kHz, the file
    // is long enough for the shortest loop of a stream.
    const std::string bytes = adpcm_wav(48000);
    for (const PlayedLoop& loop :
         {PlayedLoop{.start = 6001, .end = 30003}, PlayedLoop{.start = 20000, .end = 48000}}) {
        check_loop(RangeContext("line.wav", bytes, loop_settings("stream", loop)), loop, 48000);
        RangeContext small("line.wav", bytes, loop_settings("stream", loop), small_blocks,
                           no_change);
        small.host.streams.set_mode(MemoryStreams::Mode::deferred);
        check_loop(small, loop, 48000);
    }
}

TEST_CASE("start position and loop points: a stream of a decoder plug-in uses its seek") {
    for (const std::uint32_t priming : {0U, 100U}) {
        ByteDecoder decoder;
        decoder.unit = 64;
        decoder.priming = priming;
        const auto opened = [&decoder](rkau_context* context) { decoder.add_to(context); };
        const std::string bytes = byte_file(48000 + priming);
        RangeContext once("sound.tst", bytes, "load = 'stream'", small_blocks, opened);
        once.host.streams.set_mode(MemoryStreams::Mode::deferred);
        check_starts(once, {1, 65, 28000, 47999}, 48000);
        const PlayedLoop loop{.start = 6001, .end = 30003};
        RangeContext looped("sound.tst", bytes, loop_settings("stream", loop), small_blocks,
                            opened);
        looped.host.streams.set_mode(MemoryStreams::Mode::deferred);
        check_loop(looped, loop, 48000);
    }
}

TEST_CASE("loop points: a WAV stream finds the smpl chunk after its samples") {
    const std::string bytes =
        with_chunks(ramp_wav(48000), loop_chunk({{.type = 0, .start = 6000, .last = 29999}}));
    const PlayedLoop loop{.start = 6000, .end = 30000};
    // With and without the marker memory of a context with notifications.
    check_loop(RangeContext("ramp.wav", bytes, "load = 'stream'\nloop = true"), loop, 48000);
    const RangeContext notified(
        "ramp.wav", bytes, "load = 'stream'\nloop = true",
        [](rkau_context_desc& desc) {
            small_blocks(desc);
            desc.notifications.notify = [](void*, const rkau_notification*) {};
        },
        no_change);
    check_loop(notified, loop, 48000);
    CHECK(notified.host.diagnostics.text().empty());
}

TEST_CASE("loop points: bad points of a stream are a warning when it opens") {
    const RangeContext range("ramp.wav", ramp_wav(48000),
                             "load = 'stream'\nloop = true\nloop_start = 1000\nloop_end = 12999");
    check_loop(range, {.start = 0, .end = 48000}, 48000);
    CHECK(range.host.diagnostics.text().starts_with(
        "warning ramp.wav:0:0 the stream has a loop that is too short for a sound that decodes "
        "while it plays; the whole sound loops (the load mode 'decoded' takes each loop)\n"));
    const RangeContext late("ramp.wav", ramp_wav(48000),
                            "load = 'stream'\nloop = true\nloop_start = 1000\nloop_end = 48001");
    check_loop(late, {.start = 1000, .end = 48000}, 48000);
    CHECK(late.host.diagnostics.text().starts_with(
        "warning ramp.wav:0:0 the stream has a loop end after its last frame; the loop ends at "
        "the last frame\n"));
}

TEST_CASE("loop points: a stream that fits in its ring plays its intro once") {
    // The samples end at the end of the file, and the ring has room for the
    // next pass before the loop points are known.
    const std::string wav = ramp_wav(24000);
    for (const PlayedLoop& loop :
         {PlayedLoop{.start = 6000, .end = 23000}, PlayedLoop{.start = 6000, .end = 24000}}) {
        for (const MemoryStreams::Mode mode :
             {MemoryStreams::Mode::synchronous, MemoryStreams::Mode::deferred}) {
            RangeContext range("ramp.wav", wav, loop_settings("stream", loop));
            range.host.streams.set_mode(mode);
            check_loop(range, loop, 24000);
        }
    }
    const PlayedLoop adpcm{.start = 20000, .end = 90000};
    check_loop(RangeContext("line.wav", adpcm_wav(98000), loop_settings("stream", adpcm)), adpcm,
               98000);
    ByteDecoder decoder;
    const auto opened = [&decoder](rkau_context* context) { decoder.add_to(context); };
    for (const PlayedLoop& loop :
         {PlayedLoop{.start = 6001, .end = 46000}, PlayedLoop{.start = 6001, .end = 20000}}) {
        check_loop(RangeContext(
                       "sound.tst", byte_file(48000), loop_settings("stream", loop),
                       [](rkau_context_desc&) {}, opened),
                   loop, 48000);
    }
}

TEST_CASE("loop points: a WAV stream finds the smpl chunk after a large chunk") {
    // A cover image of some blocks, and an odd size with its padding byte.
    const std::string bytes = with_chunks(
        ramp_wav(48000), wav_chunk("id3 ", std::string(40001, 'x')) + wav_chunk("note", "abc") +
                             loop_chunk({{.type = 0, .start = 6000, .last = 29999}}));
    const PlayedLoop loop{.start = 6000, .end = 30000};
    for (const MemoryStreams::Mode mode :
         {MemoryStreams::Mode::synchronous, MemoryStreams::Mode::deferred}) {
        RangeContext range("ramp.wav", bytes, "load = 'stream'\nloop = true");
        range.host.streams.set_mode(mode);
        check_loop(range, loop, 48000);
        RangeContext small("ramp.wav", bytes, "load = 'stream'\nloop = true", small_blocks,
                           no_change);
        small.host.streams.set_mode(mode);
        check_loop(small, loop, 48000);
        CHECK(small.host.streams.errors() == 0);
    }
}

TEST_CASE("play position: a looped stream of a decoder plug-in with no frame count") {
    ByteDecoder decoder;
    decoder.hides_frame_count = true;
    const RangeContext range(
        "sound.tst", byte_file(48000), "load = 'stream'\nloop = true\nloop_start = 12000",
        [](rkau_context_desc&) {}, [&decoder](rkau_context* context) { decoder.add_to(context); });
    REQUIRE(range.ok());
    for (const std::size_t start : {0U, 24000U}) {
        const rkau_instance instance = range.play_at(static_cast<double>(start) / rate);
        // To 4800 frames after the loop start, in the second and the third pass.
        static_cast<void>(range.render(48000 - start + 4800));
        CHECK(range.position(instance) == 16800.0 / rate);
        static_cast<void>(range.render(36000));
        CHECK(range.position(instance) == 16800.0 / rate);
        CHECK(rkau_instance_stop(range.context, instance, 0.0F) == RKAU_OK);
        range.settle();
        static_cast<void>(range.render(1));
    }
}

TEST_CASE("play position: a stream of a decoder plug-in with no frame count stands at its end") {
    ByteDecoder decoder;
    decoder.hides_frame_count = true;
    const RangeContext range(
        "sound.tst", byte_file(4800), "load = 'stream'", [](rkau_context_desc&) {},
        [&decoder](rkau_context* context) { decoder.add_to(context); });
    REQUIRE(range.ok());
    const rkau_instance instance = range.play_at(0.0);
    std::vector<float> samples(std::size_t{5000} * 2);
    rkau_context_render(range.context, samples.data(), 5000);
    CHECK(range.position(instance) == 0.1);
}
