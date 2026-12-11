// Tests of event files, event play and instance stop through the C API.
#include "global_new_counter.hpp"
#include "golden_wav.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"
#include "wav_bytes.hpp"

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::matches_golden_wav;
using rakit::test::TestContext;
using rakit::test::TestHost;
using rakit::test::WavAudio;

namespace {

// The bytes of an input_*.wav file of the golden folder.
std::string fixture(std::string_view name) {
    const std::optional<std::string> bytes =
        rakit::test::read_file_bytes(std::string(RAKIT_AUDIO_GOLDEN_DIR) + "/" + std::string(name));
    return bytes ? *bytes : std::string();
}

rkau_result load(rkau_context* context, std::string_view path) {
    return rkau_event_file_load(context, path.data(), path.size());
}

rkau_event_id find(rkau_context* context, std::string_view name) {
    rkau_event_id event = 0;
    rkau_event_find(context, name.data(), name.size(), &event);
    return event;
}

// Moves the context forward by one game frame of no time.
void update(rkau_context* context) {
    CHECK(rkau_context_update(context, 0.0F) == RKAU_OK);
}

// Renders `frames` frames and gives them as WAV audio.
WavAudio render(rkau_context* context, std::uint32_t frames, std::uint32_t channels = 2) {
    WavAudio audio{
        .sample_rate = rakit::test::default_sample_rate,
        .channel_count = channels,
        .samples = std::vector<float>(std::size_t{frames} * channels, 99.0F),
    };
    rkau_context_render(context, audio.samples.data(), frames);
    return audio;
}

void append(WavAudio& audio, const WavAudio& more) {
    audio.samples.insert(audio.samples.end(), more.samples.begin(), more.samples.end());
}

float peak(const WavAudio& audio) {
    float largest = 0.0F;
    for (const float sample : audio.samples) {
        largest = std::fmax(largest, std::fabs(sample));
    }
    return largest;
}

// The largest change between two frames of the left channel.
float largest_step(const WavAudio& audio) {
    float largest = 0.0F;
    for (std::size_t index = 2; index < audio.samples.size(); index += 2) {
        largest = std::fmax(largest, std::fabs(audio.samples[index] - audio.samples[index - 2]));
    }
    return largest;
}

// A host with one event file, sfx/events.toml, whose event "tone" plays
// sfx/tone.wav.
void add_tone_event(TestHost& host) {
    host.files.add("sfx/events.toml", "[events.tone]\nsounds = ['tone.wav']\n");
    host.files.add("sfx/tone.wav", fixture("input_tone_16bit_mono.wav"));
}

// A context of `host` with pool sizes and a channel count.
class SizedContext {
  public:
    SizedContext(TestHost& host, std::uint32_t max_voices, std::uint32_t max_instances,
                 std::uint32_t max_commands, std::uint32_t channels = 2) {
        rkau_context_desc desc = host.context_desc();
        desc.max_voices = max_voices;
        desc.max_instances = max_instances;
        desc.max_commands = max_commands;
        desc.channel_count = channels;
        result_ = rkau_context_create(&desc, &context_);
    }
    ~SizedContext() { rkau_context_destroy(context_); }
    SizedContext(const SizedContext&) = delete;
    SizedContext& operator=(const SizedContext&) = delete;
    SizedContext(SizedContext&&) = delete;
    SizedContext& operator=(SizedContext&&) = delete;

    [[nodiscard]] rkau_result result() const noexcept { return result_; }
    [[nodiscard]] rkau_context* get() const noexcept { return context_; }

  private:
    rkau_context* context_ = nullptr;
    rkau_result result_ = RKAU_ERROR_INVALID_ARGUMENT;
};

} // namespace

TEST_CASE("event play renders the sound of an event file as the golden") {
    TestHost host;
    add_tone_event(host);
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "sfx/events.toml") == RKAU_OK);
    CHECK(host.diagnostics.text().empty());
    CHECK(host.files.live_files() == 0);
    const rkau_event_id tone = find(context.get(), "tone");
    REQUIRE(tone != 0);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), tone, &instance) == RKAU_OK);
    CHECK(instance != 0);
    REQUIRE(rkau_context_update(context.get(), 1.0F / 60.0F) == RKAU_OK);
    // Several render calls of different sizes give the same output as one.
    WavAudio audio = render(context.get(), 1000);
    append(audio, render(context.get(), 1));
    append(audio, render(context.get(), 13399));
    CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "event_tone_stereo", audio));
}

TEST_CASE("event play starts the sound only at the next update") {
    TestHost host;
    add_tone_event(host);
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "sfx/events.toml") == RKAU_OK);
    REQUIRE(rkau_event_play(context.get(), find(context.get(), "tone"), nullptr) == RKAU_OK);
    CHECK(peak(render(context.get(), 480)) == 0.0F);
    update(context.get());
    CHECK(peak(render(context.get(), 480)) > 0.4F);
}

TEST_CASE("event play without a handle plays the sound (fire and forget)") {
    TestHost host;
    add_tone_event(host);
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "sfx/events.toml") == RKAU_OK);
    REQUIRE(rkau_event_play(context.get(), find(context.get(), "tone"), nullptr) == RKAU_OK);
    update(context.get());
    CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "event_tone_stereo",
                             render(context.get(), 14400)));
}

TEST_CASE("instance stop fades the sound out with no click, as the golden") {
    TestHost host;
    add_tone_event(host);
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "sfx/events.toml") == RKAU_OK);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), find(context.get(), "tone"), &instance) == RKAU_OK);
    update(context.get());
    WavAudio audio = render(context.get(), 4800);
    REQUIRE(rkau_instance_stop(context.get(), instance, 0.05F) == RKAU_OK);
    update(context.get());
    append(audio, render(context.get(), 4800));
    CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "event_stop_fade_stereo", audio));
    // No click: no step between two frames is larger than the steepest
    // step of the tone itself (2 pi 440 / 48000 x 0.5 = 0.029).
    CHECK(largest_step(audio) < 0.03F);
}

TEST_CASE("instance stop with no fade stops the sound at once") {
    TestHost host;
    add_tone_event(host);
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "sfx/events.toml") == RKAU_OK);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), find(context.get(), "tone"), &instance) == RKAU_OK);
    update(context.get());
    CHECK(peak(render(context.get(), 480)) > 0.4F);
    REQUIRE(rkau_instance_stop(context.get(), instance, 0.0F) == RKAU_OK);
    update(context.get());
    CHECK(peak(render(context.get(), 480)) == 0.0F);
}

TEST_CASE("instance stop before the update means that the sound never starts") {
    TestHost host;
    add_tone_event(host);
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "sfx/events.toml") == RKAU_OK);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), find(context.get(), "tone"), &instance) == RKAU_OK);
    REQUIRE(rkau_instance_stop(context.get(), instance, 1.0F) == RKAU_OK);
    update(context.get());
    CHECK(peak(render(context.get(), 4800)) == 0.0F);
    CHECK(rkau_instance_stop(context.get(), instance, 0.0F) == RKAU_ERROR_STALE_HANDLE);
}

TEST_CASE("a second instance stop starts a new fade from the volume at that time") {
    TestHost host;
    add_tone_event(host);
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "sfx/events.toml") == RKAU_OK);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), find(context.get(), "tone"), &instance) == RKAU_OK);
    update(context.get());
    // A fade of 2400 frames, and after 1200 frames (half way, at volume
    // 0.5) a fade of 1200 frames: the second fade starts at 0.5, not at 1,
    // and the sound is silent after it.
    REQUIRE(rkau_instance_stop(context.get(), instance, 0.05F) == RKAU_OK);
    update(context.get());
    const WavAudio first = render(context.get(), 1200);
    REQUIRE(rkau_instance_stop(context.get(), instance, 0.025F) == RKAU_OK);
    update(context.get());
    const WavAudio second = render(context.get(), 1200);
    CHECK(peak(first) > 0.4F);
    // The tone has amplitude 0.5: at volume 0.5 or less, its peak is 0.25.
    CHECK(peak(second) < 0.251F);
    CHECK(peak(second) > 0.2F);
    CHECK(peak(render(context.get(), 1200)) == 0.0F);
}

TEST_CASE("a stale handle gives an error and changes nothing") {
    TestHost host;
    add_tone_event(host);
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "sfx/events.toml") == RKAU_OK);
    const rkau_event_id tone = find(context.get(), "tone");
    rkau_instance first = 0;
    REQUIRE(rkau_event_play(context.get(), tone, &first) == RKAU_OK);
    update(context.get());
    render(context.get(), 12000);
    // The sound ended, but the handle stays valid until an update sees it.
    CHECK(rkau_instance_stop(context.get(), first, 0.0F) == RKAU_OK);
    update(context.get());
    update(context.get());
    CHECK(rkau_instance_stop(context.get(), first, 0.0F) == RKAU_ERROR_STALE_HANDLE);
}

TEST_CASE("a stale handle does not stop a new instance in the same slot") {
    TestHost host;
    add_tone_event(host);
    const SizedContext context(host, 1, 1, 0);
    REQUIRE(context.result() == RKAU_OK);
    REQUIRE(load(context.get(), "sfx/events.toml") == RKAU_OK);
    const rkau_event_id tone = find(context.get(), "tone");
    rkau_instance first = 0;
    REQUIRE(rkau_event_play(context.get(), tone, &first) == RKAU_OK);
    REQUIRE(rkau_instance_stop(context.get(), first, 0.0F) == RKAU_OK);
    update(context.get());
    // The pool has one instance, so the new one uses the same slot.
    rkau_instance second = 0;
    REQUIRE(rkau_event_play(context.get(), tone, &second) == RKAU_OK);
    CHECK(second != first);
    update(context.get());
    CHECK(rkau_instance_stop(context.get(), first, 0.0F) == RKAU_ERROR_STALE_HANDLE);
    update(context.get());
    CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "event_tone_stereo",
                             render(context.get(), 14400)));
}

TEST_CASE("an instance ends also when the host stops it again at each update") {
    TestHost host;
    add_tone_event(host);
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "sfx/events.toml") == RKAU_OK);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), find(context.get(), "tone"), &instance) == RKAU_OK);
    update(context.get());
    rkau_result result = RKAU_OK;
    for (int frame = 0; frame < 10 && result == RKAU_OK; ++frame) {
        render(context.get(), 4800);
        result = rkau_instance_stop(context.get(), instance, 1.0F);
        update(context.get());
    }
    CHECK(result == RKAU_ERROR_STALE_HANDLE);
}

TEST_CASE("instance stop rejects a handle that was never given and a bad fade") {
    TestHost host;
    add_tone_event(host);
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "sfx/events.toml") == RKAU_OK);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), find(context.get(), "tone"), &instance) == RKAU_OK);
    CHECK(rkau_instance_stop(context.get(), 0, 0.0F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_instance_stop(context.get(), (std::uint64_t{1} << 32U) | 100000U, 0.0F) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_instance_stop(context.get(), instance, -0.5F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_instance_stop(context.get(), instance, -1.0001F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_instance_stop(context.get(), instance, -std::numeric_limits<float>::infinity()) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_instance_stop(context.get(), instance, std::numeric_limits<float>::quiet_NaN()) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_instance_stop(context.get(), instance, std::numeric_limits<float>::infinity()) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_instance_stop(nullptr, instance, 0.0F) == RKAU_ERROR_INVALID_ARGUMENT);
    // The instance still plays.
    update(context.get());
    CHECK(peak(render(context.get(), 480)) > 0.4F);
}

TEST_CASE("instance stop accepts a very long fade") {
    TestHost host;
    add_tone_event(host);
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "sfx/events.toml") == RKAU_OK);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), find(context.get(), "tone"), &instance) == RKAU_OK);
    update(context.get());
    CHECK(rkau_instance_stop(context.get(), instance, 1e30F) == RKAU_OK);
    update(context.get());
    CHECK(peak(render(context.get(), 480)) > 0.4F);
}

TEST_CASE("event play of a 24 kHz file resamples it to the output rate as the golden") {
    TestHost host;
    host.files.add("events.toml", "[events.low]\nsounds = ['low.wav']\n");
    host.files.add("low.wav", fixture("input_tone_24k_float_mono.wav"));
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "events.toml") == RKAU_OK);
    REQUIRE(rkau_event_play(context.get(), find(context.get(), "low"), nullptr) == RKAU_OK);
    update(context.get());
    CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "event_resample_stereo",
                             render(context.get(), 12800)));
}

TEST_CASE("event play of a 24 kHz stereo file interpolates both channels") {
    TestHost host;
    host.files.add("events.toml", "[events.pair]\nsounds = ['pair.wav']\n");
    rakit::test::WavSpec spec;
    spec.encoding = rakit::test::WavEncoding::float32;
    spec.channel_count = 2;
    spec.sample_rate = 24000;
    host.files.add("pair.wav", rakit::test::make_wav(spec, {0.5, -0.5, 0.25, -0.75}));
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "events.toml") == RKAU_OK);
    REQUIRE(rkau_event_play(context.get(), find(context.get(), "pair"), nullptr) == RKAU_OK);
    update(context.get());
    // Each second output frame is half way to the next file frame, on the
    // 4-point Hermite curve through the frames, with 0 before the first and
    // after the last one. Worked by hand: at x = 0.5 the curve through
    // 0, 0.5, 0.25, 0 gives 0.421875.
    const WavAudio audio = render(context.get(), 5);
    CHECK(audio.samples == std::vector<float>({0.5F, -0.5F, 0.421875F, -0.703125F, 0.25F, -0.75F,
                                               0.109375F, -0.390625F, 0.0F, 0.0F}));
}

TEST_CASE("event play of a stereo file in a 5.1 output uses only the front pair") {
    TestHost host;
    host.files.add("events.toml", "[events.stereo]\nsounds = ['stereo.wav']\n");
    host.files.add("stereo.wav", fixture("input_stereo_24bit.wav"));
    const SizedContext context(host, 0, 0, 0, 6);
    REQUIRE(context.result() == RKAU_OK);
    REQUIRE(load(context.get(), "events.toml") == RKAU_OK);
    REQUIRE(rkau_event_play(context.get(), find(context.get(), "stereo"), nullptr) == RKAU_OK);
    update(context.get());
    CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "event_stereo_in_5_1",
                             render(context.get(), 4800, 6)));
}

TEST_CASE("two instances of one event mix together") {
    TestHost host;
    add_tone_event(host);
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "sfx/events.toml") == RKAU_OK);
    const rkau_event_id tone = find(context.get(), "tone");
    REQUIRE(rkau_event_play(context.get(), tone, nullptr) == RKAU_OK);
    REQUIRE(rkau_event_play(context.get(), tone, nullptr) == RKAU_OK);
    update(context.get());
    const float twice = peak(render(context.get(), 480));
    CHECK(twice > 0.99F);
    CHECK(twice < 1.01F);
}

TEST_CASE("event find gives each event id and NOT_FOUND for other names") {
    TestHost host;
    host.files.add("a.toml",
                   "[events.one]\nsounds = ['x.wav']\n[events.two]\nsounds = ['x.wav']\n");
    host.files.add("x.wav", rakit::test::make_wav(rakit::test::WavSpec(), {0.5}));
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "a.toml") == RKAU_OK);
    const rkau_event_id one = find(context.get(), "one");
    const rkau_event_id two = find(context.get(), "two");
    CHECK(one != 0);
    CHECK(two != 0);
    CHECK(one != two);
    rkau_event_id event = 77;
    CHECK(rkau_event_find(context.get(), "three", 5, &event) == RKAU_ERROR_NOT_FOUND);
    CHECK(event == 0);
    CHECK(rkau_event_find(context.get(), "on", 2, &event) == RKAU_ERROR_NOT_FOUND);
    CHECK(rkau_event_find(context.get(), nullptr, 1, &event) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_event_find(nullptr, "one", 3, &event) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_event_find(context.get(), "one", 3, nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    // Two events with the same file load it once.
    CHECK(host.files.loads("x.wav") == 1);
}

TEST_CASE("event play rejects an id that event find never gave and a null context") {
    TestHost host;
    add_tone_event(host);
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "sfx/events.toml") == RKAU_OK);
    rkau_instance instance = 5;
    CHECK(rkau_event_play(context.get(), 0, &instance) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(instance == 0);
    CHECK(rkau_event_play(context.get(), 2, &instance) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_event_play(nullptr, 1, &instance) == RKAU_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("event play gives POOL_FULL when no instance is free") {
    TestHost host;
    add_tone_event(host);
    {
        const SizedContext context(host, 8, 2, 0);
        REQUIRE(context.result() == RKAU_OK);
        REQUIRE(load(context.get(), "sfx/events.toml") == RKAU_OK);
        const rkau_event_id tone = find(context.get(), "tone");
        CHECK(rkau_event_play(context.get(), tone, nullptr) == RKAU_OK);
        CHECK(rkau_event_play(context.get(), tone, nullptr) == RKAU_OK);
        rkau_instance instance = 9;
        CHECK(rkau_event_play(context.get(), tone, &instance) == RKAU_ERROR_POOL_FULL);
        CHECK(instance == 0);
    }
}

TEST_CASE("event play gives POOL_FULL when no voice is free, until a sound ends") {
    TestHost host;
    add_tone_event(host);
    host.files.add("sfx/silent.toml", "[events.missing]\nsounds = ['missing.wav']\n");
    {
        const SizedContext context(host, 1, 8, 0);
        REQUIRE(context.result() == RKAU_OK);
        REQUIRE(load(context.get(), "sfx/events.toml") == RKAU_OK);
        REQUIRE(load(context.get(), "sfx/silent.toml") == RKAU_OK);
        const rkau_event_id tone = find(context.get(), "tone");
        CHECK(rkau_event_play(context.get(), tone, nullptr) == RKAU_OK);
        CHECK(rkau_event_play(context.get(), tone, nullptr) == RKAU_ERROR_POOL_FULL);
        // An event with no sound needs no voice.
        CHECK(rkau_event_play(context.get(), find(context.get(), "missing"), nullptr) == RKAU_OK);
        // When the sound ends, its voice is free again.
        update(context.get());
        render(context.get(), 12000);
        update(context.get());
        CHECK(rkau_event_play(context.get(), tone, nullptr) == RKAU_OK);
    }
}

TEST_CASE("a full command queue sends the rest of the changes at later updates") {
    TestHost host;
    add_tone_event(host);
    const SizedContext context(host, 0, 0, 1);
    REQUIRE(context.result() == RKAU_OK);
    REQUIRE(load(context.get(), "sfx/events.toml") == RKAU_OK);
    const rkau_event_id tone = find(context.get(), "tone");
    REQUIRE(rkau_event_play(context.get(), tone, nullptr) == RKAU_OK);
    REQUIRE(rkau_event_play(context.get(), tone, nullptr) == RKAU_OK);
    update(context.get());
    // One start fits in the queue: one tone plays.
    const float one = peak(render(context.get(), 240));
    update(context.get());
    // The second one starts 240 frames later.
    const float two = peak(render(context.get(), 240));
    CHECK(one > 0.4F);
    CHECK(one < 0.51F);
    CHECK(two > 0.51F);
}

TEST_CASE("event file load reports a missing sound file as a warning and the event plays nothing") {
    TestHost host;
    host.files.add("sfx/events.toml", "[events.gone]\nsounds = ['gone.wav']\n");
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "sfx/events.toml") == RKAU_OK);
    CHECK(host.diagnostics.text() ==
          "warning sfx/events.toml:2:11 the host cannot give the sound file 'sfx/gone.wav'\n");
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), find(context.get(), "gone"), &instance) == RKAU_OK);
    CHECK(rkau_instance_stop(context.get(), instance, 0.0F) == RKAU_OK);
    update(context.get());
    CHECK(peak(render(context.get(), 480)) == 0.0F);
    CHECK(rkau_instance_stop(context.get(), instance, 0.0F) == RKAU_ERROR_STALE_HANDLE);
}

TEST_CASE("event file load reports a sound file that it cannot decode as a warning") {
    TestHost host;
    host.files.add("events.toml", "[events.bad]\nsounds = ['bad.wav']\n");
    host.files.add("bad.wav", "not a wav file");
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "events.toml") == RKAU_OK);
    CHECK(host.diagnostics.text() == "warning events.toml:2:11 cannot use the sound file "
                                     "'bad.wav': the file is not a WAV file\n");
    CHECK(find(context.get(), "bad") != 0);
    CHECK(host.files.live_files() == 0);
}

TEST_CASE("event file load finds sounds next to an event file with a backslash path") {
    TestHost host;
    host.files.add("sfx\\events.toml", "[events.tone]\nsounds = ['tone.wav']\n");
    host.files.add("sfx\\tone.wav", fixture("input_tone_16bit_mono.wav"));
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "sfx\\events.toml") == RKAU_OK);
    CHECK(host.diagnostics.text().empty());
    CHECK(host.files.loads("sfx\\tone.wav") == 1);
}

TEST_CASE("event file load loads a broken or missing sound file once for all its events") {
    TestHost host;
    host.files.add("events.toml",
                   "[events.a]\nsounds = ['bad.wav']\n[events.b]\nsounds = ['bad.wav']\n"
                   "[events.c]\nsounds = ['gone.wav']\n[events.d]\nsounds = ['gone.wav']\n");
    host.files.add("bad.wav", "not a wav file");
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "events.toml") == RKAU_OK);
    CHECK(host.files.loads("bad.wav") == 1);
    CHECK(host.files.loads("gone.wav") == 1);
    // Each event gets the warning at its own sound path.
    CHECK(host.diagnostics.text() ==
          "warning events.toml:2:11 cannot use the sound file 'bad.wav': the file is not a WAV "
          "file\n"
          "warning events.toml:4:11 cannot use the sound file 'bad.wav': the file is not a WAV "
          "file\n"
          "warning events.toml:6:11 the host cannot give the sound file 'gone.wav'\n"
          "warning events.toml:8:11 the host cannot give the sound file 'gone.wav'\n");
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), find(context.get(), "b"), &instance) == RKAU_OK);
    update(context.get());
    CHECK(rkau_instance_stop(context.get(), instance, 0.0F) == RKAU_ERROR_STALE_HANDLE);
}

TEST_CASE("a later event file load asks the host again for a sound file that failed") {
    TestHost host;
    host.files.add("first.toml", "[events.a]\nsounds = ['late.wav']\n");
    host.files.add("second.toml", "[events.b]\nsounds = ['late.wav']\n");
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "first.toml") == RKAU_OK);
    CHECK(host.diagnostics.text() ==
          "warning first.toml:2:11 the host cannot give the sound file 'late.wav'\n");
    // The file exists now, for example after the designer copied it.
    host.files.add("late.wav", fixture("input_tone_16bit_mono.wav"));
    REQUIRE(load(context.get(), "second.toml") == RKAU_OK);
    CHECK(host.files.loads("late.wav") == 2);
    CHECK(host.diagnostics.text() ==
          "warning first.toml:2:11 the host cannot give the sound file 'late.wav'\n");
    REQUIRE(rkau_event_play(context.get(), find(context.get(), "b"), nullptr) == RKAU_OK);
    update(context.get());
    CHECK(peak(render(context.get(), 480)) > 0.4F);
}

TEST_CASE("a later event file load asks the host once for a sound that still fails") {
    TestHost host;
    host.files.add("first.toml", "[events.a]\nsounds = ['late.wav']\n");
    host.files.add("second.toml",
                   "[events.b]\nsounds = ['late.wav']\n[events.c]\nsounds = ['late.wav']\n");
    host.files.add("third.toml", "[events.d]\nsounds = ['late.wav']\n");
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "first.toml") == RKAU_OK);
    REQUIRE(load(context.get(), "second.toml") == RKAU_OK);
    CHECK(host.files.loads("late.wav") == 2);
    // Now the file is there, but it is not a WAV file.
    host.files.add("late.wav", "not a wav file");
    REQUIRE(load(context.get(), "third.toml") == RKAU_OK);
    CHECK(host.files.loads("late.wav") == 3);
    CHECK(host.diagnostics.text() ==
          "warning first.toml:2:11 the host cannot give the sound file 'late.wav'\n"
          "warning second.toml:2:11 the host cannot give the sound file 'late.wav'\n"
          "warning second.toml:4:11 the host cannot give the sound file 'late.wav'\n"
          "warning third.toml:2:11 cannot use the sound file 'late.wav': the file is not a WAV "
          "file\n");
}

TEST_CASE("event file load gives the line and column of a TOML error and loads nothing") {
    TestHost host;
    host.files.add("sfx/events.toml", "[events.a]\nsounds ['a.wav']\n");
    const TestContext context(host);
    REQUIRE(context.ok());
    CHECK(load(context.get(), "sfx/events.toml") == RKAU_ERROR_INVALID_FILE);
    CHECK(host.diagnostics.text() == "error sfx/events.toml:2:8 expected '=' after the key\n");
    CHECK(find(context.get(), "a") == 0);
    CHECK(host.files.live_files() == 0);
    CHECK(host.allocator.live_allocations(RKAU_MEMORY_TAG_TEMPORARY) == 0);
}

TEST_CASE("event file load warns about an unknown key and loads the event") {
    TestHost host;
    add_tone_event(host);
    host.files.add("sfx/events.toml", "[events.tone]\nsounds = ['tone.wav']\nvolume = -3\n");
    const TestContext context(host);
    REQUIRE(context.ok());
    CHECK(load(context.get(), "sfx/events.toml") == RKAU_OK);
    CHECK(host.diagnostics.text() == "warning sfx/events.toml:3:1 unknown key 'volume'\n");
    CHECK(find(context.get(), "tone") != 0);
}

namespace {

// A host whose diagnostics callback loads another event file: a call that
// the library refuses during a load.
struct NestedLoad {
    rkau_context* context = nullptr;
    std::string path;
    rkau_result result = RKAU_OK;
    int calls = 0;

    static void report(void* user_data, const rkau_diagnostic* /*diagnostic*/) noexcept {
        auto* self = static_cast<NestedLoad*>(user_data);
        if (self->calls++ == 0) {
            self->result = load(self->context, self->path);
        }
    }
};

} // namespace

TEST_CASE("event file load refuses a load from inside the diagnostics callback") {
    for (const std::string nested : {"sfx/other.toml", "sfx/events.toml"}) {
        TestHost host;
        add_tone_event(host);
        host.files.add("sfx/events.toml", "[events.m1]\nsounds = ['gone.wav']\n"
                                          "[events.m2]\nsounds = ['tone.wav']\n");
        host.files.add("sfx/other.toml", "[events.o1]\nsounds = ['tone.wav']\n");
        NestedLoad nested_load{.context = nullptr, .path = nested, .result = RKAU_OK, .calls = 0};
        rkau_context_desc desc = host.context_desc();
        desc.diagnostics = {.user_data = &nested_load, .report = &NestedLoad::report};
        REQUIRE(rkau_context_create(&desc, &nested_load.context) == RKAU_OK);
        CHECK(load(nested_load.context, "sfx/events.toml") == RKAU_OK);
        CHECK(nested_load.result == RKAU_ERROR_INVALID_ARGUMENT);
        CHECK(find(nested_load.context, "m1") != 0);
        CHECK(find(nested_load.context, "m2") != 0);
        CHECK(find(nested_load.context, "o1") == 0);
        // The other file loads after the outer load, and the outer file
        // stays loaded once.
        CHECK(load(nested_load.context, "sfx/other.toml") == RKAU_OK);
        CHECK(load(nested_load.context, "sfx/events.toml") == RKAU_ERROR_INVALID_ARGUMENT);
        rkau_context_destroy(nested_load.context);
        CHECK(host.allocator.live_allocations() == 0);
    }
}

namespace {

// A file interface that gives each file as null data with size 0: an empty
// file, as a host can give it.
struct NullFiles {
    int loads = 0;
    int releases = 0;

    static rkau_result load(void* user_data, const char* /*path*/, std::size_t /*path_length*/,
                            const void** out_data, std::size_t* out_size) noexcept {
        ++static_cast<NullFiles*>(user_data)->loads;
        *out_data = nullptr;
        *out_size = 0;
        return RKAU_OK;
    }
    static void release(void* user_data, const void* /*data*/, std::size_t /*size*/) noexcept {
        ++static_cast<NullFiles*>(user_data)->releases;
    }
};

// A diagnostics callback that destroys its context: a call that the library
// refuses during a load.
struct DestroyInCallback {
    rkau_context* context = nullptr;
    rkau_result result = RKAU_OK;

    static void report(void* user_data, const rkau_diagnostic* /*diagnostic*/) noexcept {
        auto* self = static_cast<DestroyInCallback*>(user_data);
        self->result = rkau_context_destroy(self->context);
    }
};

} // namespace

TEST_CASE("event file load releases a file that the host gave as null data") {
    TestHost host;
    NullFiles files;
    rkau_context_desc desc = host.context_desc();
    desc.files = {.user_data = &files, .load = &NullFiles::load, .release = &NullFiles::release};
    rkau_context* context = nullptr;
    REQUIRE(rkau_context_create(&desc, &context) == RKAU_OK);
    CHECK(load(context, "empty.toml") == RKAU_OK);
    CHECK(files.loads == 1);
    CHECK(files.releases == 1);
    rkau_context_destroy(context);
}

TEST_CASE("context destroy refuses a destroy from inside the diagnostics callback of a load") {
    TestHost host;
    host.files.add("events.toml", "[events.a]\nsounds = ['gone.wav']\n");
    DestroyInCallback destroyer;
    rkau_context_desc desc = host.context_desc();
    desc.diagnostics = {.user_data = &destroyer, .report = &DestroyInCallback::report};
    REQUIRE(rkau_context_create(&desc, &destroyer.context) == RKAU_OK);
    CHECK(load(destroyer.context, "events.toml") == RKAU_OK);
    CHECK(destroyer.result == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(find(destroyer.context, "a") != 0);
    CHECK(rkau_context_destroy(destroyer.context) == RKAU_OK);
    CHECK(host.allocator.live_allocations() == 0);
}

TEST_CASE("event file load gives FILE_READ for a missing event file") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    CHECK(load(context.get(), "nothing.toml") == RKAU_ERROR_FILE_READ);
    CHECK(host.diagnostics.text() == "error nothing.toml:0:0 the host cannot give the file\n");
}

TEST_CASE("event file load gives an error for an event that another file has") {
    TestHost host;
    add_tone_event(host);
    host.files.add("sfx/more.toml", "[events.other]\nsounds = ['tone.wav']\n"
                                    "[events.tone]\nsounds = ['tone.wav']\n");
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "sfx/events.toml") == RKAU_OK);
    CHECK(load(context.get(), "sfx/more.toml") == RKAU_ERROR_INVALID_FILE);
    CHECK(host.diagnostics.text() ==
          "error sfx/more.toml:3:9 the event 'tone' is in another event file\n");
    CHECK(find(context.get(), "other") == 0);
}

TEST_CASE("event file load rejects a path that is loaded, a null path and a null context") {
    TestHost host;
    add_tone_event(host);
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "sfx/events.toml") == RKAU_OK);
    CHECK(load(context.get(), "sfx/events.toml") == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_event_file_load(context.get(), nullptr, 3) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_event_file_load(nullptr, "a", 1) == RKAU_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("event file load needs a file interface") {
    TestHost host;
    add_tone_event(host);
    rkau_context_desc desc = host.context_desc();
    desc.files = rkau_file_interface{};
    rkau_context* context = nullptr;
    REQUIRE(rkau_context_create(&desc, &context) == RKAU_OK);
    CHECK(load(context, "sfx/events.toml") == RKAU_ERROR_INVALID_ARGUMENT);
    rkau_context_destroy(context);
}

namespace {

// Loads the tone event file when the allocator gives `allowed` blocks and
// then none. After an out-of-memory failure, checks that the load changed
// nothing and that the same load works then.
rkau_result load_with_allocations(TestHost& host, std::size_t allowed) {
    const TestContext context(host);
    if (!context.ok()) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::size_t events_before = host.allocator.live_allocations(RKAU_MEMORY_TAG_EVENT);
    host.allocator.fail_after(allowed);
    const rkau_result result = load(context.get(), "sfx/events.toml");
    host.allocator.fail_after(1000000);
    if (result == RKAU_OK) {
        return result;
    }
    CHECK(result == RKAU_ERROR_OUT_OF_MEMORY);
    // The lists of events, variants, sounds and files and the two name
    // indexes can keep the room that they got, but nothing else stays.
    CHECK(host.allocator.live_allocations(RKAU_MEMORY_TAG_EVENT) <= events_before + 6);
    CHECK(host.allocator.live_allocations(RKAU_MEMORY_TAG_SOUND) == 0);
    CHECK(host.allocator.live_allocations(RKAU_MEMORY_TAG_TEMPORARY) == 0);
    CHECK(host.files.live_files() == 0);
    CHECK(find(context.get(), "tone") == 0);
    CHECK(load(context.get(), "sfx/events.toml") == RKAU_OK);
    return result;
}

} // namespace

TEST_CASE("event file load gives out of memory at each failed allocation and changes nothing") {
    for (std::size_t allowed = 0;; ++allowed) {
        TestHost host;
        add_tone_event(host);
        const rkau_result result = load_with_allocations(host, allowed);
        // No block stays after the destroy: the failed load leaked nothing.
        CHECK(host.allocator.live_allocations() == 0);
        CHECK(host.allocator.errors() == 0);
        if (result == RKAU_OK) {
            CHECK(allowed > 0);
            break;
        }
    }
}

TEST_CASE("event file load removes the sounds that it added when it runs out of memory") {
    // Two events with two sound files: a failure after the first sound
    // must remove that sound too.
    for (std::size_t allowed = 0;; ++allowed) {
        TestHost host;
        add_tone_event(host);
        host.files.add("sfx/events.toml",
                       "[events.a]\nsounds = ['tone.wav']\n[events.b]\nsounds = ['other.wav']\n");
        host.files.add("sfx/other.wav", fixture("input_tone_16bit_mono.wav"));
        rkau_result result = RKAU_OK;
        {
            const TestContext context(host);
            REQUIRE(context.ok());
            host.allocator.fail_after(allowed);
            result = load(context.get(), "sfx/events.toml");
            host.allocator.fail_after(1000000);
            // Each sound has two blocks: the sound and its samples.
            CHECK(host.allocator.live_allocations(RKAU_MEMORY_TAG_SOUND) ==
                  (result == RKAU_OK ? 4U : 0U));
        }
        CHECK(host.allocator.live_allocations() == 0);
        CHECK(host.allocator.errors() == 0);
        if (result == RKAU_OK) {
            break;
        }
    }
}

namespace {

// An event file with `count` events named PREFIX0, PREFIX1, ..., each with
// its own sound file name, all served by the same WAV bytes.
void add_large_event_file(TestHost& host, const std::string& path, const std::string& prefix,
                          int count) {
    std::string text;
    const std::string tone = fixture("input_tone_16bit_mono.wav").substr(0, 1000);
    for (int index = 0; index < count; ++index) {
        const std::string name = prefix + std::to_string(index);
        text.append("[events.")
            .append(name)
            .append("]\nsounds = ['")
            .append(name)
            .append(".wav']\n");
        host.files.add(name + ".wav", tone);
    }
    host.files.add(path, text);
}

double seconds_to_load(rkau_context* context, const std::string& path) {
    const auto start = std::chrono::steady_clock::now();
    CHECK(load(context, path) == RKAU_OK);
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

} // namespace

// The checks for names that other files have and for sounds that are loaded
// must not scan all loaded events and sounds: the 5th file of 16,000 events
// once took 3.6 seconds. The test compares the time of a late load with the
// time of the first one on the same machine.
TEST_CASE("event file load takes about the same time for each file of the same size") {
    TestHost host;
    constexpr int files = 6;
    for (int file = 0; file < files; ++file) {
        add_large_event_file(host, "f" + std::to_string(file) + ".toml",
                             "e" + std::to_string(file) + "x", 4000);
    }
    const TestContext context(host);
    REQUIRE(context.ok());
    const double first = seconds_to_load(context.get(), "f0.toml");
    double last = 0.0;
    for (int file = 1; file < files; ++file) {
        last = seconds_to_load(context.get(), "f" + std::to_string(file) + ".toml");
    }
    CHECK(last < (3.0 * first) + 0.05);
    CHECK(find(context.get(), "e5x3999") != 0);
}

namespace {

// Loads second.toml, which names late.wav (missing at the load of
// first.toml, there now) and other.wav, when the allocator gives `allowed`
// blocks. After a failure, checks that the context did not change: the
// re-read late.wav keeps no samples, and the next load asks the host again.
rkau_result load_after_reread(std::size_t allowed) {
    TestHost host;
    host.files.add("first.toml", "[events.a]\nsounds = ['late.wav']\n");
    host.files.add("second.toml",
                   "[events.b]\nsounds = ['late.wav']\n[events.c]\nsounds = ['other.wav']\n");
    host.files.add("other.wav", fixture("input_tone_16bit_mono.wav"));
    rkau_result result = RKAU_OK;
    {
        const TestContext context(host);
        if (!context.ok() || load(context.get(), "first.toml") != RKAU_OK) {
            return RKAU_ERROR_INVALID_ARGUMENT;
        }
        host.files.add("late.wav", fixture("input_tone_16bit_mono.wav"));
        const std::size_t sounds_before = host.allocator.live_allocations(RKAU_MEMORY_TAG_SOUND);
        host.allocator.fail_after(allowed);
        result = load(context.get(), "second.toml");
        host.allocator.fail_after(1000000);
        if (result != RKAU_OK) {
            CHECK(result == RKAU_ERROR_OUT_OF_MEMORY);
            CHECK(host.allocator.live_allocations(RKAU_MEMORY_TAG_SOUND) == sounds_before);
            const std::size_t loads_before = host.files.loads("late.wav");
            CHECK(load(context.get(), "second.toml") == RKAU_OK);
            CHECK(host.files.loads("late.wav") == loads_before + 1);
            CHECK(rkau_event_play(context.get(), find(context.get(), "b"), nullptr) == RKAU_OK);
            update(context.get());
            CHECK(peak(render(context.get(), 480)) > 0.4F);
        }
    }
    CHECK(host.allocator.live_allocations() == 0);
    CHECK(host.allocator.errors() == 0);
    return result;
}

} // namespace

TEST_CASE("event file load undoes a sound re-read when it runs out of memory later") {
    for (std::size_t allowed = 0;; ++allowed) {
        if (load_after_reread(allowed) == RKAU_OK) {
            break;
        }
    }
}

TEST_CASE("context destroy releases the events, sounds and pools") {
    TestHost host;
    add_tone_event(host);
    {
        const TestContext context(host);
        REQUIRE(context.ok());
        REQUIRE(load(context.get(), "sfx/events.toml") == RKAU_OK);
        REQUIRE(rkau_event_play(context.get(), find(context.get(), "tone"), nullptr) == RKAU_OK);
        update(context.get());
        render(context.get(), 480);
        CHECK(host.allocator.live_allocations(RKAU_MEMORY_TAG_POOL) > 0);
        CHECK(host.allocator.live_allocations(RKAU_MEMORY_TAG_EVENT) > 0);
        CHECK(host.allocator.live_allocations(RKAU_MEMORY_TAG_SOUND) > 0);
        CHECK(host.allocator.live_allocations(RKAU_MEMORY_TAG_TEMPORARY) == 0);
    }
    CHECK(host.allocator.live_allocations() == 0);
    CHECK(host.allocator.errors() == 0);
}

// The audio thread must never wait for an allocator (spec, user story 67),
// and a quiet frame of the game costs no allocation (user story 68).
TEST_CASE("render and update allocate no memory while sounds play and stop") {
    TestHost host;
    add_tone_event(host);
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(load(context.get(), "sfx/events.toml") == RKAU_OK);
    const rkau_event_id tone = find(context.get(), "tone");
    std::vector<float> samples(std::size_t{512} * 2);
    const std::size_t host_before = host.allocator.total_allocations();
    const std::size_t new_before = rakit::test::global_new_calls();
    rkau_instance instance = 0;
    for (int frame = 0; frame < 40; ++frame) {
        if (frame % 10 == 0) {
            CHECK(rkau_event_play(context.get(), tone, &instance) == RKAU_OK);
        }
        if (frame % 10 == 5) {
            CHECK(rkau_instance_stop(context.get(), instance, 0.01F) == RKAU_OK);
        }
        CHECK(rkau_context_update(context.get(), 1.0F / 60.0F) == RKAU_OK);
        CHECK(rkau_context_render(context.get(), samples.data(), 512) == RKAU_OK);
    }
    CHECK(host.allocator.total_allocations() == host_before);
    CHECK(rakit::test::global_new_calls() == new_before);
}

TEST_CASE("context update rejects a null context and a bad time") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    CHECK(rkau_context_update(nullptr, 0.0F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_context_update(context.get(), -0.1F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_context_update(context.get(), std::numeric_limits<float>::quiet_NaN()) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_context_update(context.get(), std::numeric_limits<float>::infinity()) ==
          RKAU_ERROR_INVALID_ARGUMENT);
}
