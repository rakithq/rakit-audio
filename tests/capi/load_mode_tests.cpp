// Tests of Ogg Vorbis sounds and of the three load modes through the C API.
#include "global_new_counter.hpp"
#include "golden_audio.hpp"
#include "golden_wav.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"
#include "wav_bytes.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::matches_golden_wav;
using rakit::test::max_difference;
using rakit::test::peak;
using rakit::test::TestHost;
using rakit::test::WavAudio;

namespace {

constexpr float tolerance = 1e-5F;

rkau_result load(rkau_context* context, std::string_view path) {
    return rkau_event_file_load(context, path.data(), path.size());
}

rkau_event_id find(rkau_context* context, std::string_view name) {
    rkau_event_id event = 0;
    rkau_event_find(context, name.data(), name.size(), &event);
    return event;
}

// Renders `frames` stereo frames.
WavAudio render(rkau_context* context, std::uint32_t frames) {
    WavAudio audio{
        .sample_rate = rakit::test::default_sample_rate,
        .channel_count = 2,
        .samples = std::vector<float>(std::size_t{frames} * 2, 99.0F),
    };
    rkau_context_render(context, audio.samples.data(), frames);
    return audio;
}

// The frames from `first` to `first + count` of `audio`.
WavAudio frames_of(const WavAudio& audio, std::size_t first, std::size_t count) {
    WavAudio part{
        .sample_rate = audio.sample_rate,
        .channel_count = audio.channel_count,
        .samples = {},
    };
    const std::size_t channels = audio.channel_count;
    const std::size_t begin = std::min(first * channels, audio.samples.size());
    const std::size_t end = std::min((first + count) * channels, audio.samples.size());
    part.samples.assign(audio.samples.begin() + static_cast<std::ptrdiff_t>(begin),
                        audio.samples.begin() + static_cast<std::ptrdiff_t>(end));
    return part;
}

// The event file of the loop fixture with `settings` (TOML lines), for the
// files of the host and its streams.
void add_loop_event(TestHost& host, std::string_view settings) {
    host.files.add("music/events.toml",
                   "[events.music]\nsounds = ['loop.ogg']\n" + std::string(settings) + "\n");
    host.files.add("music/loop.ogg", rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg"));
    host.streams.add("music/loop.ogg", rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg"));
}

// A context of a host, destroyed at the end of the test.
class Context {
  public:
    explicit Context(const rkau_context_desc& desc) noexcept
        : result_(rkau_context_create(&desc, &context_)) {}
    ~Context() { rkau_context_destroy(context_); }
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
    Context(Context&&) = delete;
    Context& operator=(Context&&) = delete;

    [[nodiscard]] bool ok() const noexcept { return result_ == RKAU_OK; }
    [[nodiscard]] rkau_context* get() const noexcept { return context_; }

  private:
    rkau_context* context_ = nullptr;
    rkau_result result_;
};

// Loads the loop fixture with `settings`, plays it and renders `frames`.
WavAudio play_loop_fixture(std::string_view settings, std::uint32_t frames) {
    TestHost host;
    add_loop_event(host, settings);
    const Context context(host.context_desc());
    if (!context.ok() || load(context.get(), "music/events.toml") != RKAU_OK) {
        return {};
    }
    rkau_event_play(context.get(), find(context.get(), "music"), nullptr);
    rkau_context_update(context.get(), 0.0F);
    return render(context.get(), frames);
}

} // namespace

TEST_CASE("a vorbis event plays the samples of libvorbis in each load mode") {
    const WavAudio decoded = rakit::test::golden_audio("vorbis_loop_stereo_decoded.wav");
    REQUIRE(decoded.frame_count() == 12000);
    for (const std::string_view mode : {"compressed", "decoded", "stream"}) {
        const WavAudio played = play_loop_fixture("load = '" + std::string(mode) + "'", 12800);
        CHECK(max_difference(frames_of(played, 0, 12000).samples, decoded.samples) <= tolerance);
        // Silence after the end.
        CHECK(peak(frames_of(played, 12000, 800).samples) == 0.0F);
    }
}

TEST_CASE("a looped vorbis event plays its loop point with no gap in each load mode") {
    for (const std::string_view mode : {"compressed", "decoded", "stream"}) {
        const WavAudio played =
            play_loop_fixture("load = '" + std::string(mode) + "'\nloop = true", 40000);
        // The golden holds 2400 frames before and after the first loop point
        // (frame 12000), and the second loop point is the same.
        CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "event_vorbis_loop_point",
                                 frames_of(played, 9600, 4800), tolerance));
        CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "event_vorbis_loop_point",
                                 frames_of(played, 21600, 4800), tolerance));
    }
}

TEST_CASE("a looped wav event plays its loop point with no gap") {
    TestHost host;
    const std::string wav = rakit::test::make_wav(
        rakit::test::WavSpec{.encoding = rakit::test::WavEncoding::float32, .channel_count = 1},
        {0.1, 0.2, 0.3});
    host.files.add("events.toml", "[events.a]\nsounds = ['a.wav']\nloop = true\n");
    host.files.add("a.wav", wav);
    const Context context(host.context_desc());
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "events.toml") == RKAU_OK);
    REQUIRE(rkau_event_play(context.get(), find(context.get(), "a"), nullptr) == RKAU_OK);
    rkau_context_update(context.get(), 0.0F);
    const WavAudio played = render(context.get(), 7);
    const std::vector<float> wanted = {
        0.1F, 0.1F, 0.2F, 0.2F, 0.3F, 0.3F, 0.1F, 0.1F, 0.2F, 0.2F, 0.3F, 0.3F, 0.1F, 0.1F,
    };
    CHECK(played.samples == wanted);
}

TEST_CASE("a looped vorbis event plays until a stop") {
    TestHost host;
    add_loop_event(host, "loop = true");
    const Context context(host.context_desc());
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "music/events.toml") == RKAU_OK);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), find(context.get(), "music"), &instance) == RKAU_OK);
    for (int frame = 0; frame < 20; ++frame) {
        rkau_context_update(context.get(), 0.0F);
        CHECK(peak(render(context.get(), 4800).samples) > 0.1F);
    }
    CHECK(rkau_instance_stop(context.get(), instance, 0.0F) == RKAU_OK);
    rkau_context_update(context.get(), 0.0F);
    CHECK(peak(render(context.get(), 256).samples) == 0.0F);
    rkau_context_update(context.get(), 0.0F);
    CHECK(rkau_instance_stop(context.get(), instance, 0.0F) == RKAU_ERROR_STALE_HANDLE);
}

TEST_CASE("compressed vorbis sounds with the same encoder settings share their tables") {
    // The bytes that the sounds of an event file use, or 0 after an error.
    const auto sound_bytes = [](std::string_view sounds) -> std::size_t {
        TestHost host;
        host.files.add("events.toml", "[events.a]\nsounds = [" + std::string(sounds) + "]\n");
        const std::string sound = rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg");
        host.files.add("one.ogg", sound);
        host.files.add("two.ogg", sound);
        const Context context(host.context_desc());
        return context.ok() && load(context.get(), "events.toml") == RKAU_OK
                   ? host.allocator.live_bytes(RKAU_MEMORY_TAG_SOUND)
                   : 0;
    };
    const std::size_t one = sound_bytes("'one.ogg'");
    const std::size_t two = sound_bytes("'one.ogg', 'two.ogg'");
    CHECK(two > one);
    // The tables are most of the memory of a sound.
    CHECK(two - one < one / 4);
}

TEST_CASE("a compressed vorbis sound keeps the host file until the context is destroyed") {
    TestHost host;
    add_loop_event(host, "");
    {
        const Context context(host.context_desc());
        REQUIRE(context.ok());
        REQUIRE(load(context.get(), "music/events.toml") == RKAU_OK);
        CHECK(host.files.live_files() == 1);
        CHECK(host.diagnostics.text().empty());
    }
    CHECK(host.files.live_files() == 0);
    CHECK(host.files.errors() == 0);
    CHECK(host.allocator.live_allocations() == 0);
}

TEST_CASE("a decoded vorbis sound gives the host file back at once") {
    TestHost host;
    add_loop_event(host, "load = 'decoded'");
    const Context context(host.context_desc());
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "music/events.toml") == RKAU_OK);
    CHECK(host.files.live_files() == 0);
    CHECK(host.allocator.live_allocations(RKAU_MEMORY_TAG_TEMPORARY) == 0);
    CHECK(host.allocator.live_bytes(RKAU_MEMORY_TAG_SOUND) >= std::size_t{12000} * 2 * 4);
}

TEST_CASE("one file in two load modes loads as two sounds") {
    TestHost host;
    host.files.add("events.toml", "[events.a]\nsounds = ['loop.ogg']\nload = 'decoded'\n"
                                  "[events.b]\nsounds = ['loop.ogg']\n"
                                  "[events.c]\nsounds = ['loop.ogg']\nload = 'decoded'\n");
    host.files.add("loop.ogg", rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg"));
    const Context context(host.context_desc());
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "events.toml") == RKAU_OK);
    CHECK(host.files.loads("loop.ogg") == 2);
    CHECK(host.files.live_files() == 1);
}

TEST_CASE("a vorbis file that needs more decoder memory is a load warning and plays nothing") {
    for (const std::string_view mode : {"compressed", "decoded"}) {
        TestHost host;
        add_loop_event(host, "load = '" + std::string(mode) + "'");
        rkau_context_desc desc = host.context_desc();
        desc.decoder_memory_size = 64 * 1024;
        const Context context(desc);
        REQUIRE(context.ok());
        REQUIRE(load(context.get(), "music/events.toml") == RKAU_OK);
        CHECK(host.diagnostics.text() ==
              "warning music/events.toml:2:11 cannot use the sound file 'music/loop.ogg': the "
              "sound needs more decoder memory than decoder_memory_size gives\n");
        CHECK(host.files.live_files() == 0);
        rkau_instance instance = 0;
        REQUIRE(rkau_event_play(context.get(), find(context.get(), "music"), &instance) == RKAU_OK);
        rkau_context_update(context.get(), 0.0F);
        CHECK(peak(render(context.get(), 1024).samples) == 0.0F);
    }
}

TEST_CASE("a broken vorbis file is a load warning in each load mode that reads it at load") {
    std::string broken = rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg");
    broken.resize(200);
    for (const std::string_view mode : {"compressed", "decoded"}) {
        TestHost host;
        host.files.add("events.toml",
                       "[events.a]\nsounds = ['a.ogg']\nload = '" + std::string(mode) + "'\n");
        host.files.add("a.ogg", broken);
        const Context context(host.context_desc());
        REQUIRE(context.ok());
        REQUIRE(load(context.get(), "events.toml") == RKAU_OK);
        CHECK(host.diagnostics.text() ==
              "warning events.toml:2:11 cannot use the sound file 'a.ogg': the file ends before "
              "the end of its Vorbis headers\n");
        CHECK(host.files.live_files() == 0);
    }
}

TEST_CASE("the load mode stream with no stream interface loads the sound as compressed") {
    TestHost host;
    add_loop_event(host, "load = 'stream'");
    rkau_context_desc desc = host.context_desc();
    desc.streams = rkau_stream_interface{};
    const Context context(desc);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "music/events.toml") == RKAU_OK);
    CHECK(host.diagnostics.text() ==
          "warning music/events.toml:2:11 the load mode 'stream' needs a stream interface; the "
          "sound loads with the mode 'compressed'\n");
    CHECK(host.files.live_files() == 1);
    REQUIRE(rkau_event_play(context.get(), find(context.get(), "music"), nullptr) == RKAU_OK);
    rkau_context_update(context.get(), 0.0F);
    CHECK(max_difference(render(context.get(), 12000).samples,
                         rakit::test::golden_audio("vorbis_loop_stereo_decoded.wav").samples) <=
          tolerance);
}

TEST_CASE("a stream sound that the host cannot open is a load warning") {
    TestHost host;
    host.files.add("events.toml", "[events.a]\nsounds = ['missing.ogg']\nload = 'stream'\n");
    const Context context(host.context_desc());
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "events.toml") == RKAU_OK);
    CHECK(host.diagnostics.text() ==
          "warning events.toml:2:11 the host cannot give the sound file 'missing.ogg'\n");
    CHECK(host.streams.open_streams() == 0);
}

TEST_CASE("render allocates no memory while compressed and stream sounds play and loop") {
    TestHost host;
    host.files.add("events.toml", "[events.c]\nsounds = ['loop.ogg']\nloop = true\n"
                                  "[events.s]\nsounds = ['loop.ogg']\nload = 'stream'\n"
                                  "loop = true\n");
    host.files.add("loop.ogg", rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg"));
    host.streams.add("loop.ogg", rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg"));
    const Context context(host.context_desc());
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "events.toml") == RKAU_OK);
    REQUIRE(rkau_event_play(context.get(), find(context.get(), "c"), nullptr) == RKAU_OK);
    REQUIRE(rkau_event_play(context.get(), find(context.get(), "s"), nullptr) == RKAU_OK);
    rkau_context_update(context.get(), 0.0F);
    std::vector<float> block(std::size_t{4800} * 2);
    const std::size_t host_before = host.allocator.total_allocations();
    const std::size_t new_before = rakit::test::global_new_calls();
    // Ten loops of the file.
    for (int call = 0; call < 25; ++call) {
        CHECK(rkau_context_render(context.get(), block.data(), 4800) == RKAU_OK);
    }
    CHECK(host.allocator.total_allocations() == host_before);
    CHECK(rakit::test::global_new_calls() == new_before);
    CHECK(std::ranges::any_of(block, [](float sample) { return sample != 0.0F; }));
}

TEST_CASE("a looped vorbis event with no audio ends, in each load mode") {
    const std::string bytes = rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg");
    // The first two pages hold the three headers.
    const std::string headers = bytes.substr(0, 4376);
    for (const std::string_view mode : {"compressed", "decoded", "stream"}) {
        TestHost host;
        host.files.add("events.toml", "[events.a]\nsounds = ['a.ogg']\nloop = true\nload = '" +
                                          std::string(mode) + "'\n");
        host.files.add("a.ogg", headers);
        host.streams.add("a.ogg", headers);
        const Context context(host.context_desc());
        REQUIRE(context.ok());
        REQUIRE(load(context.get(), "events.toml") == RKAU_OK);
        CHECK(host.diagnostics.text().empty());
        rkau_instance instance = 0;
        REQUIRE(rkau_event_play(context.get(), find(context.get(), "a"), &instance) == RKAU_OK);
        for (int step = 0; step < 3; ++step) {
            rkau_context_update(context.get(), 0.0F);
            CHECK(peak(render(context.get(), 1024).samples) == 0.0F);
        }
        CHECK(rkau_instance_stop(context.get(), instance, 0.0F) == RKAU_ERROR_STALE_HANDLE);
    }
}

// A compressed Vorbis sound keeps the bytes of the host: a load that fails
// later must give them back with the sound.
TEST_CASE("a vorbis load that runs out of memory gives back each host file and changes nothing") {
    for (std::size_t allowed = 0;; ++allowed) {
        TestHost host;
        host.files.add("events.toml", "[events.a]\nsounds = ['a.ogg']\n"
                                      "[events.b]\nsounds = ['b.ogg']\nload = 'decoded'\n"
                                      "[events.c]\nsounds = ['b.ogg']\n");
        host.files.add("a.ogg", rakit::test::golden_bytes("input_vorbis_tone_mono.ogg"));
        host.files.add("b.ogg", rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg"));
        const rakit::test::TestContext context(host);
        REQUIRE(context.ok());
        host.allocator.fail_after(allowed);
        const rkau_result result = load(context.get(), "events.toml");
        host.allocator.fail_after(1000000);
        if (result == RKAU_OK) {
            CHECK(host.files.live_files() == 2);
            break;
        }
        CHECK(result == RKAU_ERROR_OUT_OF_MEMORY);
        CHECK(host.files.live_files() == 0);
        CHECK(host.allocator.live_allocations(RKAU_MEMORY_TAG_SOUND) == 0);
        CHECK(host.allocator.live_allocations(RKAU_MEMORY_TAG_TEMPORARY) == 0);
        CHECK(find(context.get(), "a") == 0);
        CHECK(load(context.get(), "events.toml") == RKAU_OK);
        CHECK(host.files.live_files() == 2);
    }
}

// The resampler reads the frames after the play position: at the loop
// point, these are the first frames of the sound.
TEST_CASE("a looped and resampled wav event interpolates across its loop point") {
    TestHost host;
    const std::string wav = rakit::test::make_wav(
        rakit::test::WavSpec{
            .encoding = rakit::test::WavEncoding::float32,
            .channel_count = 1,
            .sample_rate = 24000,
        },
        {0.125, 0.25, 0.375});
    host.files.add("events.toml", "[events.a]\nsounds = ['a.wav']\nloop = true\n");
    host.files.add("a.wav", wav);
    const Context context(host.context_desc());
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "events.toml") == RKAU_OK);
    REQUIRE(rkau_event_play(context.get(), find(context.get(), "a"), nullptr) == RKAU_OK);
    rkau_context_update(context.get(), 0.0F);
    const WavAudio played = render(context.get(), 8);
    // Left channel: each second frame is half way between two frames on the
    // Hermite curve of the resampler, which reads the frames from the start
    // again after the last one (values from the x-form of
    // src/core/resampler.hpp with these samples).
    const std::vector<float> wanted = {
        0.125F, 0.1640625F, 0.25F, 0.3359375F, 0.375F, 0.25F, 0.125F, 0.1640625F,
    };
    std::vector<float> left;
    for (std::size_t index = 0; index < played.samples.size(); index += 2) {
        left.push_back(played.samples[index]);
    }
    CHECK(left == wanted);
}
