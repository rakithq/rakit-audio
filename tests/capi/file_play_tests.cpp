// Tests of files that play by their path, with no event file, through the C
// API: WAV files and the files of a decoder plug-in.
#include "byte_decoder.hpp"
#include "file_context.hpp"
#include "golden_audio.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_test.hpp"
#include "wav_chunks.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::adpcm_wav;
using rakit::test::byte_file;
using rakit::test::ByteDecoder;
using rakit::test::count_differences;
using rakit::test::file_desc;
using rakit::test::FileContext;
using rakit::test::load_modes;
using rakit::test::loop_chunk;
using rakit::test::marker_chunks;
using rakit::test::peak;
using rakit::test::ramp_at;
using rakit::test::ramp_wav;
using rakit::test::value_at;
using rakit::test::with_chunks;

namespace {

// The left channel of ramp.wav from frame `first` on, and silence after its
// end.
std::vector<float> ramp(std::size_t first, std::size_t frames, std::size_t file_frames) {
    std::vector<float> samples(frames);
    for (std::size_t frame = 0; frame < frames && first + frame < file_frames; ++frame) {
        samples[frame] = ramp_at(first + frame);
    }
    return samples;
}

// The left channel of ramp.wav from its start, with the loop from `start` to
// `end`.
std::vector<float> looped_ramp(std::size_t start, std::size_t end, std::size_t frames) {
    std::vector<float> samples;
    samples.reserve(frames);
    for (std::size_t frame = 0; samples.size() < frames;) {
        samples.push_back(ramp_at(frame));
        frame = frame + 1 == end ? start : frame + 1;
    }
    return samples;
}

std::vector<float> left_of(const std::vector<float>& stereo) {
    std::vector<float> left;
    left.reserve(stereo.size() / 2);
    for (std::size_t index = 0; index < stereo.size(); index += 2) {
        left.push_back(stereo[index]);
    }
    return left;
}

// The left channel after the fade in of a start in the middle of a sound.
std::vector<float> after_fade(const std::vector<float>& samples) {
    constexpr std::size_t fade_frames = 240;
    return {samples.begin() + fade_frames, samples.end()};
}

bool contains(const std::string& text, std::string_view part) {
    return text.contains(part);
}

rkau_result load_mix(FileContext& files, const std::string& toml) {
    files.host.files.add("mix.toml", toml);
    constexpr std::string_view path = "mix.toml";
    return rkau_mix_load(files.get(), path.data(), path.size());
}

} // namespace

TEST_CASE("file play: a path alone gives a stream on the master bus at full volume") {
    FileContext files;
    files.add("ramp.wav", ramp_wav(1000));
    const rkau_instance instance = files.play(file_desc("ramp.wav"));
    CHECK(files.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
    files.update();
    CHECK(files.host.files.loads("ramp.wav") == 0);
    CHECK(files.host.streams.open_streams() == 1);
    CHECK(count_differences(files.render_left(1200), ramp(0, 1200, 1000), 0.0F) == 0);
    files.update();
    CHECK(files.state(instance) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(files.ended() == std::vector<rkau_instance>{instance});
    CHECK(files.host.diagnostics.text().empty());
}

TEST_CASE("file play: each load mode plays the same samples") {
    for (const rkau_load_mode mode : load_modes) {
        FileContext files;
        files.add("ramp.wav", ramp_wav(1000));
        const rkau_instance instance = files.play(file_desc("ramp.wav", mode));
        files.update();
        const bool streams = mode == RKAU_LOAD_MODE_STREAM;
        CHECK(files.host.files.loads("ramp.wav") == (streams ? 0U : 1U));
        CHECK(files.host.streams.open_streams() == (streams ? 1U : 0U));
        CHECK(count_differences(files.render_left(1200), ramp(0, 1200, 1000), 0.0F) == 0);
        files.update();
        CHECK(files.ended() == std::vector<rkau_instance>{instance});
        CHECK(files.host.diagnostics.text().empty());
    }
}

TEST_CASE("file play: the file goes back to the host after its last instance") {
    for (const rkau_load_mode mode : load_modes) {
        FileContext files;
        files.add("ramp.wav", ramp_wav(1000));
        const std::size_t before = files.host.allocator.live_allocations(RKAU_MEMORY_TAG_SOUND);
        const rkau_instance first = files.play(file_desc("ramp.wav", mode));
        files.update();
        static_cast<void>(files.render_left(500));
        const rkau_instance second = files.play(file_desc("ramp.wav", mode));
        files.update();
        // Two plays at the same time share the file.
        CHECK(files.host.files.loads("ramp.wav") == (mode == RKAU_LOAD_MODE_STREAM ? 0U : 1U));
        static_cast<void>(files.render_left(600));
        files.update();
        CHECK(files.state(first) == RKAU_INSTANCE_STATE_ENDED);
        CHECK(files.state(second) == RKAU_INSTANCE_STATE_PLAYING);
        CHECK(count_differences(files.render_left(100), ramp(600, 100, 1000), 0.0F) == 0);
        rkau_instance_stop(files.get(), second, 0.0F);
        files.update();
        static_cast<void>(files.render_left(100));
        files.update();
        CHECK(files.host.files.live_files() == 0);
        CHECK(files.host.streams.open_streams() == 0);
        CHECK(files.host.allocator.live_allocations(RKAU_MEMORY_TAG_SOUND) == before);
        // The next play loads it again.
        files.play(file_desc("ramp.wav", mode));
        CHECK(files.host.files.loads("ramp.wav") == (mode == RKAU_LOAD_MODE_STREAM ? 0U : 2U));
    }
}

TEST_CASE("file play: the description gives the bus, the volume, the fade in and the start") {
    for (const rkau_load_mode mode : load_modes) {
        FileContext files;
        files.add("ramp.wav", ramp_wav(20000));
        REQUIRE(load_mix(files, "[bus.music]\nvolume_db = -6.0\n") == RKAU_OK);

        rkau_file_play_desc desc = file_desc("ramp.wav", mode);
        desc.bus = files.bus("music");
        desc.volume_db = -14.0F;
        rkau_instance instance = files.play(desc);
        files.update();
        std::vector<float> wanted = ramp(0, 1000, 20000);
        for (float& sample : wanted) {
            sample *= 0.1F;
        }
        CHECK(count_differences(files.render_left(1000), wanted, 1e-6F) == 0);
        rkau_instance_stop(files.get(), instance, 0.0F);
        files.update();
        static_cast<void>(files.render_left(1000));

        desc = file_desc("ramp.wav", mode);
        desc.start_seconds = 9600.0 / 48000.0;
        instance = files.play(desc);
        files.settle();
        CHECK(count_differences(after_fade(files.render_left(1000)),
                                after_fade(ramp(9600, 1000, 20000)), 1e-6F) == 0);
        rkau_instance_stop(files.get(), instance, 0.0F);
        files.update();
        static_cast<void>(files.render_left(1000));

        desc = file_desc("ramp.wav", mode);
        desc.fade_in_seconds = 0.1F;
        files.play(desc);
        files.settle();
        const std::vector<float> faded = files.render_left(6000);
        // In the middle of the fade the sound is quieter than the file, and
        // after it as loud.
        CHECK(faded[2400] > 0.0F);
        CHECK(faded[2400] < ramp_at(2400) * 0.9F);
        CHECK(std::abs(faded[5000] - ramp_at(5000)) < 1e-6F);
        CHECK(files.host.diagnostics.text().empty());
    }
}

TEST_CASE("file play: a loop repeats the loop points of a WAV file, or the whole file") {
    const std::string whole = ramp_wav(24000);
    const std::string points = with_chunks(whole, loop_chunk({{.start = 6000, .last = 17999}}));
    for (const rkau_load_mode mode : load_modes) {
        for (const bool has_points : {false, true}) {
            FileContext files;
            files.add("ramp.wav", has_points ? points : whole);
            rkau_file_play_desc desc = file_desc("ramp.wav", mode);
            desc.loop = 1;
            const rkau_instance instance = files.play(desc);
            files.settle();
            const std::vector<float> wanted =
                has_points ? looped_ramp(6000, 18000, 60000) : looped_ramp(0, 24000, 60000);
            CHECK(count_differences(left_of(files.render(60000)), wanted, 0.0F) == 0);
            CHECK(files.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
            CHECK(files.host.diagnostics.text().empty());
        }
    }
}

TEST_CASE("file play: a play with a loop and one without share the file") {
    for (const rkau_load_mode mode : load_modes) {
        FileContext files;
        files.add("ramp.wav",
                  with_chunks(ramp_wav(4800), loop_chunk({{.start = 1000, .last = 3999}})));
        const rkau_instance once = files.play(file_desc("ramp.wav", mode));
        rkau_file_play_desc desc = file_desc("ramp.wav", mode);
        desc.loop = 1;
        const rkau_instance looped = files.play(desc);
        CHECK(files.host.files.loads("ramp.wav") == (mode == RKAU_LOAD_MODE_STREAM ? 0U : 1U));
        files.settle();
        static_cast<void>(files.render(9600));
        CHECK(files.state(once) == RKAU_INSTANCE_STATE_ENDED);
        CHECK(files.state(looped) == RKAU_INSTANCE_STATE_PLAYING);
    }
}

TEST_CASE("file play: a file that is not there fails with its path") {
    for (const rkau_load_mode mode : load_modes) {
        FileContext files;
        const std::size_t before = files.host.allocator.live_allocations();
        CHECK(files.fail(file_desc("gone.wav", mode)) == RKAU_ERROR_FILE_READ);
        const std::string text = files.host.diagnostics.text();
        CHECK(text.starts_with("error gone.wav:0:0 "));
        CHECK(contains(text, "cannot"));
        CHECK(files.host.allocator.live_allocations(RKAU_MEMORY_TAG_SOUND) == 0);
        CHECK(files.host.allocator.live_allocations(RKAU_MEMORY_TAG_TEMPORARY) == 0);
        CHECK(files.host.allocator.live_allocations() <= before + 1);
        files.update();
        CHECK(files.notified.empty());
    }
}

TEST_CASE("file play: a stream whose file is gone fails also while another play has it") {
    FileContext files;
    files.add("ramp.wav", ramp_wav(48000));
    const rkau_instance first = files.play(file_desc("ramp.wav"));
    files.settle();
    files.host.streams.remove("ramp.wav");
    CHECK(files.fail(file_desc("ramp.wav")) == RKAU_ERROR_FILE_READ);
    CHECK(files.host.diagnostics.text().starts_with("error ramp.wav:0:0 "));
    static_cast<void>(files.render(1024));
    CHECK(files.state(first) == RKAU_INSTANCE_STATE_PLAYING);
}

TEST_CASE("file play: a stream whose file goes before the update ends with a warning") {
    FileContext files;
    files.add("ramp.wav", ramp_wav(48000));
    const rkau_instance instance = files.play(file_desc("ramp.wav"));
    files.host.streams.remove("ramp.wav");
    files.settle();
    CHECK(files.ended() == std::vector<rkau_instance>{instance});
    CHECK(files.host.diagnostics.text().starts_with("warning ramp.wav:0:0 "));
    CHECK(contains(files.host.diagnostics.text(), "cannot open"));
}

TEST_CASE("file play: a file with no known audio fails, and a stream of it ends with a warning") {
    const std::string text_file(4000, 'x');
    for (const rkau_load_mode mode : {RKAU_LOAD_MODE_COMPRESSED, RKAU_LOAD_MODE_DECODED}) {
        FileContext files;
        files.add("notes.txt", text_file);
        CHECK(files.fail(file_desc("notes.txt", mode)) == RKAU_ERROR_INVALID_FILE);
        CHECK(files.host.diagnostics.text().starts_with("error notes.txt:0:0 "));
        CHECK(files.host.files.live_files() == 0);
    }
    for (const std::string& bytes : {text_file, std::string(), std::string("RIFF")}) {
        FileContext files;
        files.add("notes.txt", bytes);
        const rkau_instance instance = files.play(file_desc("notes.txt"));
        files.settle();
        CHECK(files.state(instance) == RKAU_INSTANCE_STATE_ENDED);
        CHECK(files.ended() == std::vector<rkau_instance>{instance});
        CHECK(files.host.diagnostics.text().starts_with("warning notes.txt:0:0 "));
        CHECK(files.host.streams.open_streams() == 0);
    }
}

TEST_CASE("file play: a stream that loses its file ends with a warning that names the path") {
    // The first reads fail.
    {
        FileContext files;
        files.add("ramp.wav", ramp_wav(48000));
        const rkau_instance instance = files.play(file_desc("ramp.wav"));
        files.host.streams.fail_reads(true);
        files.settle();
        CHECK(files.state(instance) == RKAU_INSTANCE_STATE_ENDED);
        CHECK(contains(files.host.diagnostics.text(), "warning ramp.wav:0:0 "));
        CHECK(contains(files.host.diagnostics.text(), "cannot read"));
    }
    // The reads fail in the middle of the play.
    {
        FileContext files([](rkau_context_desc& desc) { desc.stream_block_size = 4096; });
        files.add("ramp.wav", ramp_wav(48000));
        const rkau_instance instance = files.play(file_desc("ramp.wav"));
        files.settle();
        static_cast<void>(files.render(512));
        CHECK(files.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
        files.host.streams.fail_reads(true);
        static_cast<void>(files.render(48000));
        CHECK(files.state(instance) == RKAU_INSTANCE_STATE_ENDED);
        CHECK(files.host.diagnostics.text().starts_with("warning ramp.wav:0:0 "));
        CHECK(contains(files.host.diagnostics.text(), "could not read"));
    }
}

TEST_CASE("file play: a start after the end of the file ends with no warning") {
    for (const rkau_load_mode mode : load_modes) {
        FileContext files;
        files.add("ramp.wav", ramp_wav(1000));
        rkau_file_play_desc desc = file_desc("ramp.wav", mode);
        desc.start_seconds = 5.0;
        const rkau_instance instance = files.play(desc);
        files.settle();
        CHECK(files.ended() == std::vector<rkau_instance>{instance});
        CHECK(files.host.diagnostics.text().empty());
    }
}

TEST_CASE("file play: with no stream interface, a stream plays from memory with a warning") {
    FileContext files([](rkau_context_desc& desc) { desc.streams = rkau_stream_interface{}; });
    files.add("ramp.wav", ramp_wav(1000));
    files.play(file_desc("ramp.wav"));
    CHECK(files.host.files.loads("ramp.wav") == 1);
    CHECK(files.host.diagnostics.text().starts_with("warning ramp.wav:0:0 "));
    files.update();
    CHECK(count_differences(files.render_left(1200), ramp(0, 1200, 1000), 0.0F) == 0);
}

TEST_CASE("file play: a context with no interface for the load mode refuses the play") {
    FileContext no_files([](rkau_context_desc& desc) { desc.files = rkau_file_interface{}; });
    no_files.add("ramp.wav", ramp_wav(1000));
    CHECK(no_files.fail(file_desc("ramp.wav", RKAU_LOAD_MODE_DECODED)) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    no_files.play(file_desc("ramp.wav"));

    FileContext nothing([](rkau_context_desc& desc) {
        desc.files = rkau_file_interface{};
        desc.streams = rkau_stream_interface{};
    });
    CHECK(nothing.fail(file_desc("ramp.wav")) == RKAU_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("file play: full pools give POOL_FULL and load no file") {
    {
        FileContext files([](rkau_context_desc& desc) { desc.max_instances = 1; });
        files.add("ramp.wav", ramp_wav(1000));
        files.play(file_desc("ramp.wav", RKAU_LOAD_MODE_DECODED));
        files.add("other.wav", ramp_wav(1000));
        CHECK(files.fail(file_desc("other.wav", RKAU_LOAD_MODE_DECODED)) == RKAU_ERROR_POOL_FULL);
        CHECK(files.host.files.loads("other.wav") == 0);
    }
    {
        FileContext files([](rkau_context_desc& desc) { desc.max_streams = 1; });
        files.add("ramp.wav", ramp_wav(1000));
        files.play(file_desc("ramp.wav"));
        const std::size_t opens = files.host.streams.opens();
        CHECK(files.fail(file_desc("ramp.wav")) == RKAU_ERROR_POOL_FULL);
        CHECK(files.host.streams.opens() == opens);
        // A file in memory needs no stream.
        files.play(file_desc("ramp.wav", RKAU_LOAD_MODE_COMPRESSED));
    }
    {
        // Streams on all voices.
        FileContext files([](rkau_context_desc& desc) { desc.max_voices = 1; });
        files.add("ramp.wav", ramp_wav(1000));
        files.play(file_desc("ramp.wav"));
        CHECK(files.fail(file_desc("ramp.wav")) == RKAU_ERROR_POOL_FULL);
    }
}

TEST_CASE("file play: bad values give INVALID_ARGUMENT and load nothing") {
    FileContext files;
    files.add("ramp.wav", ramp_wav(1000));
    constexpr float nan = std::numeric_limits<float>::quiet_NaN();
    constexpr float infinity = std::numeric_limits<float>::infinity();
    using Change = std::function<void(rkau_file_play_desc&)>;
    const std::vector<Change> changes = {
        [](rkau_file_play_desc& desc) { desc.path = nullptr; },
        [](rkau_file_play_desc& desc) { desc.path_length = 0; },
        [](rkau_file_play_desc& desc) { desc.load_mode = 3; },
        [](rkau_file_play_desc& desc) { desc.loop = 2; },
        [](rkau_file_play_desc& desc) { desc.bus = 99; },
        [](rkau_file_play_desc& desc) { desc.volume_db = 24.1F; },
        [](rkau_file_play_desc& desc) { desc.volume_db = -96.1F; },
        [](rkau_file_play_desc& desc) { desc.volume_db = nan; },
        [](rkau_file_play_desc& desc) { desc.fade_in_seconds = -0.1F; },
        [](rkau_file_play_desc& desc) { desc.fade_in_seconds = nan; },
        [](rkau_file_play_desc& desc) { desc.fade_in_seconds = infinity; },
        [](rkau_file_play_desc& desc) { desc.start_seconds = -0.1; },
        [](rkau_file_play_desc& desc) { desc.start_seconds = std::nan(""); },
        [](rkau_file_play_desc& desc) { desc.start_seconds = HUGE_VAL; },
    };
    for (const Change& change : changes) {
        rkau_file_play_desc desc = file_desc("ramp.wav", RKAU_LOAD_MODE_DECODED);
        change(desc);
        CHECK(files.fail(desc) == RKAU_ERROR_INVALID_ARGUMENT);
    }
    for (const std::size_t size :
         {std::size_t{0}, sizeof(rkau_file_play_desc) - 1, sizeof(rkau_file_play_desc) + 1}) {
        rkau_file_play_desc desc = file_desc("ramp.wav", RKAU_LOAD_MODE_DECODED);
        desc.struct_size = static_cast<std::uint32_t>(size);
        CHECK(files.fail(desc) == RKAU_ERROR_INVALID_STRUCT_SIZE);
    }
    const rkau_file_play_desc desc = file_desc("ramp.wav", RKAU_LOAD_MODE_DECODED);
    rkau_instance instance = 99;
    CHECK(rkau_file_play(nullptr, &desc, &instance) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(instance == 0);
    CHECK(rkau_file_play(files.get(), nullptr, &instance) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(files.host.files.loads("ramp.wav") == 0);
    // The host does not need the handle.
    CHECK(rkau_file_play(files.get(), &desc, nullptr) == RKAU_OK);
}

TEST_CASE("file play: the functions of an instance work as for an event") {
    for (const rkau_load_mode mode : load_modes) {
        FileContext files;
        files.add("ramp.wav", ramp_wav(48000));
        const rkau_instance instance = files.play(file_desc("ramp.wav", mode));
        files.settle();
        static_cast<void>(files.render(4800));
        CHECK(std::abs(files.position(instance) - 0.1) < 0.02);
        CHECK(rkau_instance_set_paused(files.get(), instance, 1) == RKAU_OK);
        static_cast<void>(files.render(2400));
        CHECK(peak(files.render(256)) == 0.0F);
        CHECK(rkau_instance_set_paused(files.get(), instance, 0) == RKAU_OK);
        static_cast<void>(files.render(2400));
        CHECK(peak(files.render(256)) > 0.0F);
        CHECK(rkau_instance_stop(files.get(), instance, RKAU_FADE_EVENT) == RKAU_OK);
        static_cast<void>(files.render(1024));
        CHECK(files.state(instance) == RKAU_INSTANCE_STATE_ENDED);
        CHECK(files.ended() == std::vector<rkau_instance>{instance});
    }
}

TEST_CASE("file play: an instance of a file has no parameters and no place") {
    FileContext files;
    files.add("ramp.wav", ramp_wav(48000));
    files.host.files.add("events.toml", "[events.a]\nsounds = ['ramp.wav']\n"
                                        "params.speed = { range = [0, 1] }\n");
    REQUIRE(rkau_event_file_load(files.get(), "events.toml", 11) == RKAU_OK);
    rkau_param_id param = 0;
    REQUIRE(rkau_param_find(files.get(), "speed", 5, &param) == RKAU_OK);
    const rkau_instance instance = files.play(file_desc("ramp.wav"));
    files.settle();
    CHECK(rkau_instance_set_param(files.get(), instance, param, 0.5F) == RKAU_ERROR_NOT_FOUND);
    rkau_instance_position place{};
    place.struct_size = sizeof(place);
    CHECK(rkau_instance_set_position(files.get(), instance, &place) == RKAU_OK);
    CHECK(files.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
}

TEST_CASE("file play: rkau_instance_end_loop plays the rest of the file") {
    for (const rkau_load_mode mode : load_modes) {
        FileContext files;
        files.add("ramp.wav",
                  with_chunks(ramp_wav(4800), loop_chunk({{.start = 1000, .last = 3999}})));
        rkau_file_play_desc desc = file_desc("ramp.wav", mode);
        desc.loop = 1;
        const rkau_instance instance = files.play(desc);
        files.settle();
        static_cast<void>(files.render(9600));
        CHECK(files.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
        CHECK(rkau_instance_end_loop(files.get(), instance) == RKAU_OK);
        static_cast<void>(files.render(9600));
        CHECK(files.state(instance) == RKAU_INSTANCE_STATE_ENDED);
    }
}

TEST_CASE("file play: the ended notification can play the next file") {
    for (const rkau_load_mode mode : load_modes) {
        FileContext files;
        files.add("a.wav", ramp_wav(500));
        files.add("b.wav", ramp_wav(800));
        std::optional<rkau_instance> next;
        files.on_notify = [&](const FileContext::Notified& item) {
            if (item.type == RKAU_NOTIFICATION_ENDED && !next) {
                next = files.play(file_desc("b.wav", mode));
            }
        };
        files.play(file_desc("a.wav", mode));
        files.settle();
        static_cast<void>(files.render(1024));
        REQUIRE(next.has_value());
        files.settle();
        static_cast<void>(files.render(2048));
        CHECK(files.state(next.value_or(0)) == RKAU_INSTANCE_STATE_ENDED);
        CHECK(files.ended().size() == 2);
    }
}

TEST_CASE("file play: the markers of the file come with the event 0") {
    FileContext files;
    files.add("ramp.wav", with_chunks(ramp_wav(2000),
                                      marker_chunks({{.id = 1, .position = 500, .name = "hit"}})));
    const rkau_instance instance = files.play(file_desc("ramp.wav", RKAU_LOAD_MODE_DECODED));
    files.update();
    static_cast<void>(files.render(1024));
    REQUIRE(files.notified.size() == 1);
    CHECK(files.notified[0].type == RKAU_NOTIFICATION_MARKER);
    CHECK(files.notified[0].instance == instance);
    CHECK(files.notified[0].event == 0);
    CHECK(files.notified[0].marker == "hit");
}

TEST_CASE("file play: a file of a decoder plug-in plays") {
    for (const rkau_load_mode mode : load_modes) {
        ByteDecoder decoder;
        FileContext files;
        decoder.add_to(files.get());
        files.add("sound.tst", byte_file(4000));
        const rkau_instance instance = files.play(file_desc("sound.tst", mode));
        files.settle();
        const std::vector<float> samples = files.render(600);
        CHECK(std::abs(samples[0] - value_at(0)) < 1e-6F);
        CHECK(files.state(instance) != RKAU_INSTANCE_STATE_ENDED);
        static_cast<void>(files.render(4800));
        CHECK(files.ended() == std::vector<rkau_instance>{instance});
        CHECK(files.host.diagnostics.text().empty());
    }
}

TEST_CASE("file play: a changed file plays from the next play on") {
    const std::string loud = rakit::test::tone_wav(1000.0, 0.5, 48000);
    for (const rkau_load_mode mode : load_modes) {
        FileContext files;
        files.add("sound.wav", ramp_wav(48000));
        files.play(file_desc("sound.wav", mode));
        files.settle();
        files.add("sound.wav", loud);
        CHECK(rkau_file_changed(files.get(), "sound.wav", 9) == RKAU_OK);
        CHECK(count_differences(files.render_left(256), ramp(0, 256, 48000), 0.0F) == 0);
        rkau_bus_stop_all(files.get(), files.bus("master"), 0.0F);
        files.update();
        static_cast<void>(files.render(512));
        files.play(file_desc("sound.wav", mode));
        files.settle();
        CHECK(peak(files.render(512)) > 0.4F);
    }
}

TEST_CASE("file play: a file plays on over the loads of event files and of the mix") {
    FileContext files;
    files.add("ramp.wav", ramp_wav(48000));
    REQUIRE(load_mix(files, "[bus.music]\n") == RKAU_OK);
    constexpr std::string_view events = "events.toml";
    files.host.files.add("events.toml", "[events.a]\nsounds = ['ramp.wav']\n");
    REQUIRE(rkau_event_file_load(files.get(), events.data(), events.size()) == RKAU_OK);
    rkau_file_play_desc desc = file_desc("ramp.wav", RKAU_LOAD_MODE_COMPRESSED);
    desc.bus = files.bus("music");
    const rkau_instance instance = files.play(desc);
    files.update();
    CHECK(count_differences(files.render_left(256), ramp(0, 256, 48000), 0.0F) == 0);
    files.host.files.add("events.toml", "[events.b]\nsounds = ['ramp.wav']\n");
    CHECK(rkau_file_changed(files.get(), events.data(), events.size()) == RKAU_OK);
    // The bus of the file is gone: it plays on the master bus.
    files.host.files.add("mix.toml", "[bus.other]\n");
    CHECK(rkau_file_changed(files.get(), "mix.toml", 8) == RKAU_OK);
    static_cast<void>(files.render(2048));
    CHECK(files.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(peak(files.render(256)) > 0.0F);
    // A play on the bus that is gone uses the master bus too.
    const rkau_instance second = files.play(desc);
    files.update();
    static_cast<void>(files.render(512));
    CHECK(files.state(second) == RKAU_INSTANCE_STATE_PLAYING);
}

TEST_CASE("file play: a play from the diagnostics callback of a load is refused") {
    struct Host {
        rkau_context* context = nullptr;
        rkau_result result = RKAU_OK;
    };
    Host reporter;
    FileContext files([&](rkau_context_desc& desc) {
        desc.diagnostics = rkau_diagnostic_callback{
            .user_data = &reporter,
            .report =
                [](void* user_data, const rkau_diagnostic*) {
                    auto& self = *static_cast<Host*>(user_data);
                    const rkau_file_play_desc play = file_desc("ramp.wav");
                    self.result = rkau_file_play(self.context, &play, nullptr);
                },
        };
    });
    reporter.context = files.get();
    files.add("ramp.wav", ramp_wav(1000));
    CHECK(files.fail(file_desc("gone.wav")) == RKAU_ERROR_FILE_READ);
    CHECK(reporter.result == RKAU_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("file play: an update in the diagnostics callback of a load keeps the new sound") {
    struct Host {
        rkau_context* context = nullptr;
        int updates = 0;
    };
    Host reporter;
    FileContext files([&](rkau_context_desc& desc) {
        desc.diagnostics = rkau_diagnostic_callback{
            .user_data = &reporter,
            .report =
                [](void* user_data, const rkau_diagnostic*) {
                    auto& self = *static_cast<Host*>(user_data);
                    self.updates += rkau_context_update(self.context, 0.0F) == RKAU_OK ? 1 : 0;
                },
        };
    });
    reporter.context = files.get();
    // The marker after the end of the sound gives a warning.
    files.add("ramp.wav", with_chunks(ramp_wav(4000),
                                      marker_chunks({{.id = 1, .position = 9000, .name = "x"}})));
    files.play(file_desc("ramp.wav", RKAU_LOAD_MODE_DECODED));
    CHECK(reporter.updates == 1);
    files.update();
    CHECK(count_differences(files.render_left(4000), ramp(0, 4000, 4000), 0.001F) == 0);
}

TEST_CASE("file play: a play from the release callback of a file is refused") {
    struct Host {
        rkau_file_interface files{};
        rkau_context* context = nullptr;
        std::vector<rkau_result> results;
    };
    Host host;
    FileContext files([&](rkau_context_desc& desc) {
        host.files = desc.files;
        desc.files = rkau_file_interface{
            .user_data = &host,
            .load =
                [](void* user_data, const char* path, std::size_t length, const void** data,
                   std::size_t* size) {
                    const rkau_file_interface& inner = static_cast<Host*>(user_data)->files;
                    return inner.load(inner.user_data, path, length, data, size);
                },
            .release =
                [](void* user_data, const void* data, std::size_t size) {
                    auto& self = *static_cast<Host*>(user_data);
                    self.files.release(self.files.user_data, data, size);
                    if (self.results.size() < 8) {
                        const rkau_file_play_desc play =
                            file_desc("next.wav", RKAU_LOAD_MODE_COMPRESSED);
                        self.results.push_back(rkau_file_play(self.context, &play, nullptr));
                    }
                },
        };
    });
    host.context = files.get();
    files.add("next.wav", adpcm_wav(4000));
    for (const char* const path : {"a.wav", "b.wav", "c.wav"}) {
        // This format stays in the memory of the host while it plays.
        files.add(path, adpcm_wav(500));
        files.play(file_desc(path, RKAU_LOAD_MODE_COMPRESSED));
    }
    files.update();
    CHECK(host.results.empty());
    static_cast<void>(files.render(2048));
    CHECK(files.ended().size() == 3);
    CHECK(host.results == std::vector<rkau_result>(3, RKAU_ERROR_INVALID_ARGUMENT));
}

TEST_CASE("file play: a play in the warning of a stream keeps the warnings of the others") {
    struct Host {
        rkau_context* context = nullptr;
        std::vector<std::string> warnings;
    };
    Host reporter;
    FileContext files([&](rkau_context_desc& desc) {
        desc.diagnostics = rkau_diagnostic_callback{
            .user_data = &reporter,
            .report =
                [](void* user_data, const rkau_diagnostic* diagnostic) {
                    auto& self = *static_cast<Host*>(user_data);
                    self.warnings.emplace_back(diagnostic->file, diagnostic->file_length);
                    const rkau_file_play_desc play = file_desc("other.wav");
                    CHECK(rkau_file_play(self.context, &play, nullptr) == RKAU_OK);
                },
        };
    });
    reporter.context = files.get();
    files.add("other.wav", ramp_wav(4000));
    for (const char* const path : {"a.txt", "b.txt", "c.txt"}) {
        files.add(path, std::string(4000, 'x'));
        files.play(file_desc(path));
    }
    files.settle();
    std::ranges::sort(reporter.warnings);
    const std::vector<std::string> wanted = {"a.txt", "b.txt", "c.txt"};
    CHECK(reporter.warnings == wanted);
}

TEST_CASE("file play: a play with no memory fails, and nothing stays") {
    const std::string looped =
        with_chunks(ramp_wav(4800), loop_chunk({{.start = 1000, .last = 3999}}));
    for (const rkau_load_mode mode : load_modes) {
        std::size_t failures = 0;
        for (std::size_t allowed = 0; allowed < 64; ++allowed) {
            FileContext files;
            files.add("ramp.wav", looped);
            rkau_file_play_desc desc = file_desc("ramp.wav", mode);
            desc.loop = 1;
            files.host.allocator.fail_after(allowed);
            rkau_instance instance = 0;
            const rkau_result result = rkau_file_play(files.get(), &desc, &instance);
            files.host.allocator.fail_after(SIZE_MAX);
            if (result == RKAU_OK) {
                break;
            }
            ++failures;
            CHECK(result == RKAU_ERROR_OUT_OF_MEMORY);
            CHECK(instance == 0);
            // A file that no instance uses goes at the next update.
            files.update();
            CHECK(files.host.files.live_files() == 0);
            files.play(desc);
            files.settle();
            CHECK(peak(files.render(4800)) > 0.0F);
        }
        CHECK(failures > 0);
        CHECK(failures < 64);
    }
}

TEST_CASE("file play: the debug voices give the path of the file") {
    FileContext files;
    files.add("ramp.wav", ramp_wav(4800));
    files.play(file_desc("ramp.wav"));
    files.settle();
    rkau_debug_voice row{};
    row.struct_size = sizeof(row);
    std::uint32_t count = 0;
    REQUIRE(rkau_debug_get_voices(files.get(), &row, 1, &count) == RKAU_OK);
    REQUIRE(count == 1);
    CHECK(row.event == 0);
    CHECK(std::string_view(row.event_name, row.event_name_length) == "ramp.wav");
}
