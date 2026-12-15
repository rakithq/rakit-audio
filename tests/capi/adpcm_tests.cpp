// Tests of IMA ADPCM sounds in the three load modes through the C API. The
// expected samples come from the IMA ADPCM decoder of ffmpeg
// (tests/golden/make_adpcm_fixtures.py).
#include "golden_audio.hpp"
#include "golden_wav.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::max_difference;
using rakit::test::peak;
using rakit::test::TestHost;
using rakit::test::WavAudio;

namespace {

constexpr float tolerance = 1e-6F;
// The frames of the fixture input_adpcm_loop_stereo.wav.
constexpr std::size_t fixture_frames = 6000;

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

// The samples of the frames from `first` to `first + count` of `samples`
// with two channels.
std::vector<float> frames_of(const std::vector<float>& samples, std::size_t first,
                             std::size_t count) {
    const std::size_t begin = std::min(first * 2, samples.size());
    const std::size_t end = std::min((first + count) * 2, samples.size());
    return {samples.begin() + static_cast<std::ptrdiff_t>(begin),
            samples.begin() + static_cast<std::ptrdiff_t>(end)};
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

// Adds the event "line" of the ADPCM fixture with `settings` (TOML lines)
// to the files and the streams of `host`.
void add_adpcm_event(TestHost& host, std::string_view settings) {
    const std::string bytes = rakit::test::golden_bytes("input_adpcm_loop_stereo.wav");
    host.files.add("events.toml",
                   "[events.line]\nsounds = ['line.wav']\n" + std::string(settings) + "\n");
    host.files.add("line.wav", bytes);
    host.streams.add("line.wav", bytes);
}

// Plays the ADPCM fixture with `settings` and renders `frames`.
std::vector<float> play_adpcm(std::string_view settings, std::uint32_t frames) {
    TestHost host;
    add_adpcm_event(host, settings);
    const Context context(host.context_desc());
    const std::string_view path = "events.toml";
    if (!context.ok() || rkau_event_file_load(context.get(), path.data(), path.size()) != RKAU_OK) {
        return {};
    }
    rkau_event_play(context.get(), find(context.get(), "line"), nullptr);
    rkau_context_update(context.get(), 0.0F);
    return render(context.get(), frames).samples;
}

std::string mode_setting(std::string_view mode) {
    return "load = '" + std::string(mode) + "'";
}

} // namespace

TEST_CASE("an adpcm event plays the samples of ffmpeg in each load mode") {
    const WavAudio decoded = rakit::test::golden_audio("adpcm_loop_stereo_decoded.wav");
    REQUIRE(decoded.frame_count() == fixture_frames);
    for (const std::string_view mode : {"compressed", "decoded", "stream"}) {
        const std::vector<float> played = play_adpcm(mode_setting(mode), 6400);
        CHECK(max_difference(frames_of(played, 0, fixture_frames), decoded.samples) <= tolerance);
        // Silence after the end.
        CHECK(peak(frames_of(played, fixture_frames, 400)) == 0.0F);
    }
}

TEST_CASE("a compressed adpcm sound keeps the file and no decoded samples") {
    TestHost host;
    add_adpcm_event(host, "");
    {
        const Context context(host.context_desc());
        REQUIRE(context.ok());
        const std::string_view path = "events.toml";
        REQUIRE(rkau_event_file_load(context.get(), path.data(), path.size()) == RKAU_OK);
        CHECK(host.diagnostics.text().empty());
        CHECK(host.files.live_files() == 1);
        // The decoded samples would need 6000 frames of two floats.
        CHECK(host.allocator.live_bytes(RKAU_MEMORY_TAG_SOUND) < fixture_frames * 2 * 4 / 2);
    }
    CHECK(host.files.live_files() == 0);
    CHECK(host.allocator.live_allocations() == 0);
}

TEST_CASE("a looped adpcm event plays its loop point with no gap in each load mode") {
    const WavAudio decoded = rakit::test::golden_audio("adpcm_loop_stereo_decoded.wav");
    for (const std::string_view mode : {"compressed", "decoded", "stream"}) {
        const std::vector<float> played = play_adpcm(mode_setting(mode) + "\nloop = true", 18000);
        // Each pass plays the whole fixture again, also its part of a block
        // at the end.
        for (std::size_t pass = 0; pass < 3; ++pass) {
            CHECK(max_difference(frames_of(played, pass * fixture_frames, fixture_frames),
                                 decoded.samples) <= tolerance);
        }
    }
}

TEST_CASE("a compressed adpcm play needs no decoder") {
    TestHost host;
    add_adpcm_event(host, "");
    rkau_context_desc desc = host.context_desc();
    desc.max_decoders = 1;
    host.files.add("more.toml", "[events.vorbis]\nsounds = ['tone.ogg']\n");
    host.files.add("tone.ogg", rakit::test::golden_bytes("input_vorbis_tone_mono.ogg"));
    const Context context(desc);
    REQUIRE(context.ok());
    for (const std::string_view path : {"events.toml", "more.toml"}) {
        REQUIRE(rkau_event_file_load(context.get(), path.data(), path.size()) == RKAU_OK);
    }
    // The vorbis play takes the only decoder.
    REQUIRE(rkau_event_play(context.get(), find(context.get(), "vorbis"), nullptr) == RKAU_OK);
    CHECK(rkau_event_play(context.get(), find(context.get(), "line"), nullptr) == RKAU_OK);
    CHECK(rkau_event_play(context.get(), find(context.get(), "line"), nullptr) == RKAU_OK);
}
