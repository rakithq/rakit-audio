// Tests of Ogg Vorbis files that play by their path, and of the length of an
// Ogg Vorbis stream, through the C API.
#include "file_context.hpp"
#include "global_new_counter.hpp"
#include "golden_audio.hpp"
#include "golden_wav.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::file_desc;
using rakit::test::FileContext;
using rakit::test::golden_audio;
using rakit::test::golden_bytes;
using rakit::test::length_in_memory;
using rakit::test::load_modes;
using rakit::test::max_difference;
using rakit::test::MemoryStreams;
using rakit::test::ramp_at;
using rakit::test::ramp_wav;
using rakit::test::smallest_blocks;

namespace {

constexpr float tolerance = 1e-4F;

// The reads that have the last byte of a file of `size` bytes.
std::size_t end_reads(const FileContext& files, std::size_t size) {
    std::size_t count = 0;
    for (const MemoryStreams::ByteRange& range : files.host.streams.read_ranges()) {
        count += range.offset + range.size == size ? 1U : 0U;
    }
    return count;
}

} // namespace

TEST_CASE("file play: an Ogg Vorbis file plays in each load mode") {
    const std::string bytes = golden_bytes("input_vorbis_loop_stereo.ogg");
    const rakit::test::WavAudio golden = golden_audio("vorbis_loop_stereo_decoded.wav");
    const std::size_t frames = golden.samples.size() / 2;
    for (const rkau_load_mode mode : load_modes) {
        FileContext files;
        files.add("music.ogg", bytes);
        const rkau_instance instance = files.play(file_desc("music.ogg", mode));
        files.settle();
        CHECK(max_difference(files.render(frames), golden.samples) < tolerance);
        static_cast<void>(files.render(512));
        CHECK(files.ended() == std::vector<rkau_instance>{instance});
        CHECK(files.host.diagnostics.text().empty());
    }
}

TEST_CASE("file play: a loop repeats the loop points of an Ogg Vorbis file") {
    const std::string bytes = golden_bytes("input_vorbis_intro_loop.ogg");
    const rakit::test::WavAudio golden = golden_audio("event_vorbis_intro_loop.wav");
    for (const rkau_load_mode mode : load_modes) {
        FileContext files;
        files.add("music.ogg", bytes);
        rkau_file_play_desc desc = file_desc("music.ogg", mode);
        desc.loop = 1;
        files.play(desc);
        files.settle();
        // The golden has the 2400 frames before and after the first jump.
        static_cast<void>(files.render(96000 - 2400));
        CHECK(max_difference(files.render(golden.samples.size() / 2), golden.samples) < tolerance);
    }
}

TEST_CASE("length: an Ogg Vorbis file has an exact length in each load mode") {
    for (const std::string_view name : {"tone_mono", "chord_stereo", "loop_stereo"}) {
        const std::string prefix = "vorbis_" + std::string(name);
        const std::string bytes = golden_bytes("input_" + prefix + ".ogg");
        const rakit::test::WavAudio golden = golden_audio(prefix + "_decoded.wav");
        const double frames =
            static_cast<double>(golden.samples.size()) / static_cast<double>(golden.channel_count);
        const FileContext::Length wanted{
            .seconds = frames / static_cast<double>(golden.sample_rate),
            .kind = RKAU_LENGTH_EXACT,
        };
        for (const rkau_load_mode mode : load_modes) {
            FileContext files;
            files.add("music.ogg", bytes);
            const rkau_instance instance = files.play(file_desc("music.ogg", mode));
            files.settle();
            CHECK(files.length(instance) == wanted);
        }
    }
}

TEST_CASE("length: the first play of an Ogg Vorbis stream reads the end of the file once") {
    const std::string bytes = golden_bytes("input_vorbis_intro_loop.ogg");
    const FileContext::Length wanted = length_in_memory(bytes);
    CHECK(wanted.kind == RKAU_LENGTH_EXACT);
    FileContext files(&smallest_blocks);
    files.host.streams.set_mode(MemoryStreams::Mode::deferred);
    files.host.streams.record_reads();
    files.add("music.ogg", bytes);

    const rkau_instance first = files.play(file_desc("music.ogg"));
    CHECK(files.length(first).kind == RKAU_LENGTH_UNKNOWN);
    CHECK(rkau_context_update(files.get(), 0.0F) == RKAU_OK);
    CHECK(files.length(first).kind == RKAU_LENGTH_UNKNOWN);
    // The first blocks are there: the end of the file comes next, one update
    // later.
    files.update();
    CHECK(end_reads(files, bytes.size()) == 1);
    files.update();
    CHECK(files.length(first) == wanted);
    const std::vector<float> samples = files.render(4800);
    CHECK(rakit::test::peak(samples) > 0.0F);

    // Later plays know it, from any start and with a loop.
    for (const double start : {0.0, 0.25}) {
        for (const std::uint32_t loop : {0U, 1U}) {
            rkau_file_play_desc desc = file_desc("music.ogg");
            desc.start_seconds = start;
            desc.loop = loop;
            const rkau_instance next = files.play(desc);
            files.settle();
            CHECK(files.length(next) == wanted);
            rkau_instance_stop(files.get(), next, 0.0F);
        }
    }
    CHECK(end_reads(files, bytes.size()) == 1);
    CHECK(files.host.diagnostics.text().empty());
}

TEST_CASE("length: a play that uses the kept length plays the same samples") {
    const std::string bytes = golden_bytes("input_vorbis_intro_loop.ogg");
    constexpr std::size_t frames = 60000;
    for (const double start : {0.0, 0.3}) {
        for (const std::uint32_t loop : {0U, 1U}) {
            std::vector<std::vector<float>> plays;
            for (const bool kept : {false, true}) {
                FileContext files(&smallest_blocks);
                files.add("music.ogg", bytes);
                if (kept) {
                    const rkau_instance other = files.play(file_desc("music.ogg"));
                    files.settle();
                    rkau_instance_set_paused(files.get(), other, 1);
                    static_cast<void>(files.render(1024));
                }
                rkau_file_play_desc desc = file_desc("music.ogg");
                desc.start_seconds = start;
                desc.loop = loop;
                files.play(desc);
                files.settle();
                plays.push_back(files.render(frames));
            }
            CHECK(rakit::test::peak(plays[0]) > 0.0F);
            CHECK(max_difference(plays[1], plays[0]) == 0.0F);
        }
    }
}

TEST_CASE("length: an Ogg Vorbis stream that lost its end plays, with an estimate") {
    const std::string bytes = golden_bytes("input_vorbis_intro_loop.ogg");
    const std::string cut = bytes.substr(0, bytes.size() / 2);
    FileContext files(&smallest_blocks);
    files.add("music.ogg", cut);
    const rkau_instance instance = files.play(file_desc("music.ogg"));
    files.settle();
    const FileContext::Length length = files.length(instance);
    CHECK(length.kind == RKAU_LENGTH_ESTIMATE);
    CHECK(length.seconds > 0.0);
    CHECK(length.seconds < length_in_memory(bytes).seconds);
    CHECK(rakit::test::peak(files.render(4800)) > 0.0F);
}

TEST_CASE("length: an Ogg Vorbis stream with other bytes at its end plays with no length") {
    // More bytes than the search for the last page looks at.
    const std::string bytes =
        golden_bytes("input_vorbis_intro_loop.ogg") + std::string(2'000'000, 'x');
    FileContext files(&smallest_blocks);
    files.host.streams.record_reads();
    files.add("music.ogg", bytes);
    const rkau_instance instance = files.play(file_desc("music.ogg"));
    files.settle();
    CHECK(files.length(instance).kind == RKAU_LENGTH_UNKNOWN);
    CHECK(files.host.streams.read_ranges().size() < 60);
    CHECK(rakit::test::peak(files.render(4800)) > 0.0F);
    // The later plays do not look for it again.
    CHECK(end_reads(files, bytes.size()) == 1);
    const rkau_instance next = files.play(file_desc("music.ogg"));
    files.settle();
    CHECK(files.length(next).kind == RKAU_LENGTH_UNKNOWN);
    CHECK(end_reads(files, bytes.size()) == 1);
    CHECK(files.state(next) == RKAU_INSTANCE_STATE_PLAYING);
    // A start in the middle needs the length, and looks at the whole file.
    rkau_file_play_desc desc = file_desc("music.ogg");
    desc.start_seconds = 0.25;
    const rkau_instance middle = files.play(desc);
    for (int round = 0; round < 32; ++round) {
        files.settle();
    }
    CHECK(files.length(middle).kind == RKAU_LENGTH_EXACT);
    CHECK(files.state(middle) == RKAU_INSTANCE_STATE_PLAYING);
}

TEST_CASE("length: the search in an Ogg Vorbis stream stays in the memory of its stream") {
    // The search starts while the ring has only its first blocks. The next
    // stream has its ring after this one.
    const std::string bytes = golden_bytes("input_vorbis_intro_loop.ogg");
    for (const std::size_t reads : {std::size_t{1}, std::size_t{2}, std::size_t{3}, SIZE_MAX}) {
        for (const std::size_t more : {std::size_t{0}, std::size_t{100'000}}) {
            FileContext files([](rkau_context_desc& desc) { desc.max_streams = 2; });
            files.host.streams.set_mode(MemoryStreams::Mode::deferred);
            files.add("music.ogg", bytes + std::string(more, 'x'));
            files.add("ramp.wav", ramp_wav(48000));
            rkau_file_play_desc silent = file_desc("music.ogg");
            silent.volume_db = -96.0F;
            const rkau_instance music = files.play(silent);
            files.play(file_desc("ramp.wav"));
            for (int round = 0; round < 64; ++round) {
                CHECK(rkau_context_update(files.get(), 0.0F) == RKAU_OK);
                files.host.streams.complete_reads(reads);
            }
            CHECK(files.length(music) == length_in_memory(bytes));
            const std::vector<float> left = files.render_left(24000);
            float difference = 0.0F;
            for (std::size_t frame = 0; frame < left.size(); ++frame) {
                difference = std::max(difference, std::abs(left[frame] - ramp_at(frame)));
            }
            CHECK(difference < 0.001F);
        }
    }
}

TEST_CASE("length: a changed Ogg Vorbis file has a new length in an event") {
    // A copy that is not complete can have its full size already.
    const std::string bytes = golden_bytes("input_vorbis_intro_loop.ogg");
    const std::string part =
        bytes.substr(0, bytes.size() / 2) + std::string(bytes.size() - (bytes.size() / 2), '\0');
    FileContext files(&smallest_blocks);
    files.add("music.ogg", part);
    files.host.files.add("events.toml", "[events.a]\nsounds = ['music.ogg']\nload = 'stream'\n");
    REQUIRE(rkau_event_file_load(files.get(), "events.toml", 11) == RKAU_OK);
    rkau_event_id event = 0;
    REQUIRE(rkau_event_find(files.get(), "a", 1, &event) == RKAU_OK);
    const auto length = [&] {
        rkau_instance instance = 0;
        CHECK(rkau_event_play(files.get(), event, &instance) == RKAU_OK);
        files.settle();
        return files.length(instance);
    };
    CHECK(length().kind != RKAU_LENGTH_EXACT);
    files.add("music.ogg", bytes);
    CHECK(rkau_file_changed(files.get(), "music.ogg", 9) == RKAU_OK);
    CHECK(length() == length_in_memory(bytes));
}

TEST_CASE("length: a new file at the path of an Ogg Vorbis stream has its own length") {
    const std::string first = golden_bytes("input_vorbis_intro_loop.ogg");
    const std::string second = golden_bytes("input_vorbis_machine_mono.ogg");
    FileContext files(&smallest_blocks);
    files.add("music.ogg", first);
    const rkau_instance old = files.play(file_desc("music.ogg"));
    files.settle();
    CHECK(files.length(old) == length_in_memory(first));
    // The game does not tell the change: a stream opens its file at each play.
    files.add("music.ogg", second);
    rkau_file_play_desc desc = file_desc("music.ogg");
    desc.start_seconds = 0.1;
    const rkau_instance next = files.play(desc);
    files.settle();
    CHECK(files.length(next) == length_in_memory(second));
    CHECK(files.length(old) == length_in_memory(first));
}

TEST_CASE("the audio callback allocates no memory while a file plays by its path") {
    const std::string bytes = golden_bytes("input_vorbis_intro_loop.ogg");
    for (const rkau_load_mode mode : load_modes) {
        FileContext files(&smallest_blocks);
        files.add("music.ogg", bytes);
        rkau_file_play_desc desc = file_desc("music.ogg", mode);
        desc.loop = 1;
        const rkau_instance looped = files.play(desc);
        const rkau_instance once = files.play(file_desc("music.ogg", mode));
        const std::size_t allocations = files.host.allocator.total_allocations();
        std::vector<float> samples(std::size_t{2} * 256);
        for (int block = 0; block < 1000; ++block) {
            if (block == 600) {
                CHECK(rkau_instance_end_loop(files.get(), looped) == RKAU_OK);
            }
            // The updates allocate nothing after the play.
            files.update();
            const std::size_t heap_allocations = rakit::test::global_new_calls();
            rkau_context_render(files.get(), samples.data(), 256);
            CHECK(rakit::test::global_new_calls() == heap_allocations);
        }
        files.update();
        CHECK(files.state(looped) == RKAU_INSTANCE_STATE_ENDED);
        CHECK(files.state(once) == RKAU_INSTANCE_STATE_ENDED);
        CHECK(files.host.allocator.total_allocations() == allocations);
    }
}

TEST_CASE("file play: many Ogg Vorbis files, one after the other, keep no memory") {
    const std::vector<std::string> sources = {
        golden_bytes("input_vorbis_tone_mono.ogg"),
        golden_bytes("input_vorbis_chord_stereo.ogg"),
        golden_bytes("input_vorbis_machine_mono.ogg"),
    };
    for (const rkau_load_mode mode : load_modes) {
        FileContext files;
        const std::size_t before = files.host.allocator.live_allocations(RKAU_MEMORY_TAG_SOUND);
        for (int round = 0; round < 3; ++round) {
            for (const std::string& bytes : sources) {
                files.add("music.ogg", bytes);
                const rkau_instance instance = files.play(file_desc("music.ogg", mode));
                files.settle();
                rkau_instance_stop(files.get(), instance, 0.0F);
                static_cast<void>(files.render(1024));
                CHECK(files.state(instance) == RKAU_INSTANCE_STATE_ENDED);
                CHECK(files.host.allocator.live_allocations(RKAU_MEMORY_TAG_SOUND) == before);
            }
        }
    }
}
