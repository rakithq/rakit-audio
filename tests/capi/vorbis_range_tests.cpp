// Tests of start positions and loop points of Ogg Vorbis files through the C
// API: in memory, and as streams, which search the file for the frames.
#include "global_new_counter.hpp"
#include "golden_audio.hpp"
#include "golden_wav.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "range_context.hpp"
#include "test_host.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::check_loop;
using rakit::test::check_pitched_loop;
using rakit::test::check_starts;
using rakit::test::golden_bytes;
using rakit::test::loop_settings;
using rakit::test::max_difference;
using rakit::test::MemoryStreams;
using rakit::test::no_change;
using rakit::test::played_part;
using rakit::test::PlayedLoop;
using rakit::test::range_tolerance;
using rakit::test::RangeContext;
using rakit::test::small_blocks;

namespace {

constexpr double rate = 48000.0;
// input_vorbis_intro_loop.ogg: its frames, and the loop in its comments.
constexpr std::size_t music_frames = 120000;
constexpr PlayedLoop music_loop{.start = 24000, .end = 96000};

std::string music() {
    return golden_bytes("input_vorbis_intro_loop.ogg");
}

} // namespace

TEST_CASE("start position: an Ogg Vorbis file starts at the exact frame in each load mode") {
    const std::vector<std::size_t> starts{1, 2, 700, 23999, 60001, 119000, 119999};
    for (const std::string_view mode : {"decoded", "compressed", "stream"}) {
        const std::string settings = "load = '" + std::string(mode) + "'";
        check_starts(RangeContext("music.ogg", music(), settings), starts, music_frames);
        // A file with one or two pages.
        check_starts(
            RangeContext("line.ogg", golden_bytes("input_vorbis_loop_stereo.ogg"), settings),
            {1, 5000, 11999}, 12000);
    }
}

TEST_CASE("start position: an Ogg Vorbis stream with small late blocks finds each frame") {
    RangeContext range("music.ogg", music(), "load = 'stream'", small_blocks, no_change);
    range.host.streams.set_mode(MemoryStreams::Mode::deferred);
    std::vector<std::size_t> starts;
    for (std::size_t start = 3; start < music_frames; start += 7919) {
        starts.push_back(start);
    }
    check_starts(range, starts, music_frames);
    CHECK(range.host.streams.errors() == 0);
}

TEST_CASE("start position: an Ogg Vorbis stream after its end ends") {
    const RangeContext range("music.ogg", music(), "load = 'stream'");
    REQUIRE(range.ok());
    for (const double seconds : {2.5, 5.0, 1e300}) {
        CHECK(range.state(range.play_at(seconds)) == RKAU_INSTANCE_STATE_ENDED);
    }
}

TEST_CASE("play position: an Ogg Vorbis stream stands at its end until the next update") {
    const RangeContext range("music.ogg", music(), "load = 'stream'");
    REQUIRE(range.ok());
    for (const double seconds : {0.0, 2.0}) {
        const rkau_instance instance = range.play_at(seconds);
        static_cast<void>(range.render(static_cast<std::size_t>((2.5 - seconds) * rate) - 256));
        // The end, with no update after it.
        std::vector<float> samples(std::size_t{1024} * 2);
        rkau_context_render(range.context, samples.data(), 1024);
        CHECK(range.position(instance) == 2.5);
        range.update();
        CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
    }
}

TEST_CASE("start position: an Ogg Vorbis stream finds a frame with a few reads") {
    RangeContext range("music.ogg", music(), "load = 'stream'", small_blocks, no_change);
    REQUIRE(range.ok());
    CHECK(range.host.streams.total_reads() == 0);
    range.play_at(1.5);
    // The start of the file and its end, some steps to the frame, and the
    // ring again.
    CHECK(range.host.streams.total_reads() <= 16);
}

TEST_CASE("loop points: an Ogg Vorbis stream whose file is cut loops at its last whole page") {
    // A download that stopped: the last page is not complete.
    const std::string whole = music();
    const std::string cut = whole.substr(0, whole.size() * 6 / 10);
    const RangeContext looped("music.ogg", cut, "load = 'stream'\nloop = true\nloop_start = 24000");
    REQUIRE(looped.ok());
    const rkau_instance instance = looped.play_at(0.0);
    // The position after a jump, and where a play from the same time starts.
    static_cast<void>(looped.render(std::size_t{48000} * 4));
    CHECK(looped.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
    const double position = looped.position(instance);
    const std::vector<float> first = looped.render(4096);
    CHECK(rkau_instance_stop(looped.context, instance, 0.0F) == RKAU_OK);
    looped.settle();
    static_cast<void>(looped.render(1));
    looped.play_at(position);
    const std::vector<float> again = looped.render(4096);
    CHECK(max_difference(std::vector<float>(first.begin() + 512, first.end()),
                         std::vector<float>(again.begin() + 512, again.end())) < range_tolerance);
}

TEST_CASE("loop points: the comments of an Ogg Vorbis file give the loop in each load mode") {
    for (const std::string_view mode : {"decoded", "compressed", "stream"}) {
        const RangeContext range("music.ogg", music(),
                                 "loop = true\nload = '" + std::string(mode) + "'");
        check_loop(range, music_loop, music_frames);
        CHECK(range.host.diagnostics.text().empty());
    }
}

TEST_CASE("loop points: the event keys win over the comments of an Ogg Vorbis file") {
    for (const std::string_view mode : {"decoded", "compressed", "stream"}) {
        for (const PlayedLoop& loop : {
                 PlayedLoop{.start = 0, .end = 50001},
                 PlayedLoop{.start = 77777, .end = 120000},
                 PlayedLoop{.start = 100, .end = 12100},
             }) {
            check_loop(RangeContext("music.ogg", music(), loop_settings(mode, loop)), loop,
                       music_frames);
        }
    }
}

TEST_CASE("loop points: an Ogg Vorbis stream with small late blocks loops at the exact frames") {
    for (const PlayedLoop& loop : {
             music_loop,
             PlayedLoop{.start = 0, .end = 50001},
             PlayedLoop{.start = 77777, .end = 120000},
             PlayedLoop{.start = 30001, .end = 42001},
         }) {
        RangeContext range("music.ogg", music(), loop_settings("stream", loop), small_blocks,
                           no_change);
        range.host.streams.set_mode(MemoryStreams::Mode::deferred);
        check_loop(range, loop, music_frames);
        CHECK(range.host.streams.errors() == 0);
    }
}

TEST_CASE("loop points: a looped Ogg Vorbis file has no gap and no click at its jump") {
    const rakit::test::WavAudio golden = rakit::test::golden_audio("event_vorbis_intro_loop.wav");
    for (const std::string_view mode : {"decoded", "compressed", "stream"}) {
        const RangeContext range("music.ogg", music(),
                                 "loop = true\nload = '" + std::string(mode) + "'");
        REQUIRE(range.ok());
        range.play_at(0.0);
        const std::vector<float> played = range.render(98400);
        const std::vector<float> around(played.end() - 9600, played.end());
        // Two decoders, so a small difference.
        CHECK(max_difference(around, golden.samples) < 2e-5F);
    }
}

TEST_CASE("play position: its value starts an Ogg Vorbis file again at the same place") {
    for (const std::string_view mode : {"decoded", "compressed", "stream"}) {
        const RangeContext range("music.ogg", music(),
                                 "loop = true\nload = '" + std::string(mode) + "'");
        REQUIRE(range.ok());
        const std::vector<float> whole = range.whole(music_frames);
        const rkau_instance first = range.play_at(0.0);
        static_cast<void>(range.render(100000));
        const double seconds = range.position(first);
        CHECK(seconds == 28000.0 / rate);
        REQUIRE(rkau_instance_stop(range.context, first, 0.0F) == RKAU_OK);
        range.settle();
        static_cast<void>(range.render(256));
        range.play_at(seconds);
        CHECK(max_difference(range.render(10000), played_part(whole, 28000, 10000, music_loop)) <
              range_tolerance);
    }
}

TEST_CASE("start position: a stream whose search reads fail ends") {
    RangeContext range("music.ogg", music(), "load = 'stream'", small_blocks, no_change);
    REQUIRE(range.ok());
    range.host.streams.set_mode(MemoryStreams::Mode::deferred);
    for (int updates = 1; updates < 30; ++updates) {
        rkau_instance instance = 0;
        REQUIRE(rkau_event_play_at(range.context, range.event(), 1.5, &instance) == RKAU_OK);
        for (int count = 0; count < updates; ++count) {
            range.update();
        }
        range.host.streams.fail_reads(true);
        range.settle();
        static_cast<void>(range.render(60000));
        range.settle();
        CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
        CHECK(range.host.streams.open_streams() == 0);
        range.host.streams.fail_reads(false);
    }
}

TEST_CASE("loop points: the resampler reads over the jump of an Ogg Vorbis file") {
    check_pitched_loop("music.ogg", music(), no_change);
}

TEST_CASE("loop points: the audio callback allocates no memory at a start and at a jump") {
    for (const std::string_view mode : {"decoded", "compressed", "stream"}) {
        const RangeContext range("music.ogg", music(),
                                 "load = '" + std::string(mode) +
                                     "'\nloop = true\nloop_start = 100\nloop_end = 12100");
        REQUIRE(range.ok());
        range.play_at(0.125);
        std::vector<float> samples(std::size_t{2} * 256);
        const std::size_t host_allocations = range.host.allocator.total_allocations();
        const std::size_t heap_allocations = rakit::test::global_new_calls();
        for (int block = 0; block < 200; ++block) {
            rkau_context_render(range.context, samples.data(), 256);
            rkau_context_update(range.context, 0.0F);
        }
        CHECK(range.host.allocator.total_allocations() == host_allocations);
        CHECK(rakit::test::global_new_calls() == heap_allocations);
    }
}
