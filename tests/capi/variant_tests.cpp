// Tests of variants and random values of events through the C API: the pick
// order, the random volume and pitch, and the seed.
#include "golden_wav.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"
#include "wav_bytes.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::matches_golden_wav;
using rakit::test::TestContext;
using rakit::test::TestHost;
using rakit::test::WavAudio;
using rakit::test::WavEncoding;
using rakit::test::WavSpec;

namespace {

// The bytes of an input_*.wav file of the golden folder.
std::string fixture(std::string_view name) {
    const std::optional<std::string> bytes =
        rakit::test::read_file_bytes(std::string(RAKIT_AUDIO_GOLDEN_DIR) + "/" + std::string(name));
    return bytes ? *bytes : std::string();
}

// The frames of each variant file: 0.01 seconds at 48,000 Hz.
constexpr std::size_t variant_frames = 480;

// A float WAV file with the same value in each frame, so that the level of
// the output tells which variant played.
std::string level_wav(double level, std::size_t frames = variant_frames) {
    return rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32},
                                 std::vector<double>(frames, level));
}

// Adds v0.wav to v3.wav with the levels 0.1, 0.2, 0.3 and 0.4.
void add_level_variants(TestHost& host) {
    for (int index = 0; index < 4; ++index) {
        host.files.add("v" + std::to_string(index) + ".wav", level_wav(0.1 * (index + 1)));
    }
}

// The description of `host` with `seed`.
rkau_context_desc seeded(TestHost& host, std::uint64_t seed) {
    rkau_context_desc desc = host.context_desc();
    desc.random_seed = seed;
    return desc;
}

rkau_event_id load_event(rkau_context* context, TestHost& host, std::string_view toml,
                         std::string_view name) {
    host.files.add("events.toml", std::string(toml));
    if (rkau_event_file_load(context, "events.toml", 11) != RKAU_OK) {
        return 0;
    }
    rkau_event_id event = 0;
    rkau_event_find(context, name.data(), name.size(), &event);
    return event;
}

WavAudio render(rkau_context* context, std::uint32_t frames) {
    WavAudio audio{
        .sample_rate = rakit::test::default_sample_rate,
        .channel_count = 2,
        .samples = std::vector<float>(std::size_t{frames} * 2, 99.0F),
    };
    rkau_context_render(context, audio.samples.data(), frames);
    return audio;
}

// Plays `event` once, alone, and gives the left level in the middle of the
// sound.
float play_level(rkau_context* context, rkau_event_id event) {
    if (rkau_event_play(context, event, nullptr) != RKAU_OK) {
        return -1.0F;
    }
    rkau_context_update(context, 0.0F);
    const WavAudio audio = render(context, variant_frames);
    rkau_context_update(context, 0.0F);
    return audio.samples[variant_frames];
}

// Plays `event` `count` times and gives the index of each variant that
// played: the level in tenths, minus 1.
std::vector<int> pick_order(rkau_context* context, rkau_event_id event, int count) {
    std::vector<int> order;
    order.reserve(static_cast<std::size_t>(count));
    for (int play = 0; play < count; ++play) {
        order.push_back(static_cast<int>(std::lround(play_level(context, event) * 10.0F)) - 1);
    }
    return order;
}

// The plays of each variant in `order` (indexes 0 to 3), and the plays of
// the same variant as the play before in the last item.
std::vector<int> count_plays(const std::vector<int>& order) {
    std::vector<int> counts(5);
    for (std::size_t index = 0; index < order.size(); ++index) {
        if (order[index] < 0 || order[index] > 3) {
            return {};
        }
        ++counts[static_cast<std::size_t>(order[index])];
        if (index > 0 && order[index] == order[index - 1]) {
            ++counts[4];
        }
    }
    return counts;
}

constexpr std::string_view four_variants = "sounds = ['v0.wav', 'v1.wav', 'v2.wav', 'v3.wav']\n";

} // namespace

TEST_CASE("variant pick random with a fixed seed gives the expected order") {
    TestHost host;
    add_level_variants(host);
    const TestContext context(seeded(host, 12345));
    REQUIRE(context.ok());
    const rkau_event_id event =
        load_event(context.get(), host, "[events.step]\n" + std::string(four_variants), "step");
    REQUIRE(event != 0);
    CHECK(host.diagnostics.text().empty());
    // The order comes from the PCG32 reference in tests/golden/make_goldens.py.
    CHECK((pick_order(context.get(), event, 12) ==
           std::vector<int>{0, 1, 2, 2, 2, 0, 1, 3, 0, 2, 1, 3}));
}

TEST_CASE("variant pick random_no_repeat with a fixed seed gives the expected order") {
    TestHost host;
    add_level_variants(host);
    const TestContext context(seeded(host, 12345));
    REQUIRE(context.ok());
    const rkau_event_id event = load_event(
        context.get(), host,
        "[events.step]\npick = 'random_no_repeat'\n" + std::string(four_variants), "step");
    REQUIRE(event != 0);
    CHECK((pick_order(context.get(), event, 12) ==
           std::vector<int>{0, 2, 1, 2, 1, 3, 0, 1, 2, 0, 2, 0}));
}

TEST_CASE("variant pick random_no_repeat never plays the same variant twice in a row") {
    for (const std::string_view sounds : {
             std::string_view("sounds = ['v0.wav', 'v1.wav']\n"),
             std::string_view("sounds = ['v0.wav', 'v1.wav', 'v2.wav']\n"),
             four_variants,
         }) {
        TestHost host;
        add_level_variants(host);
        const TestContext context(seeded(host, 99));
        REQUIRE(context.ok());
        const rkau_event_id event =
            load_event(context.get(), host,
                       "[events.step]\npick = 'random_no_repeat'\n" + std::string(sounds), "step");
        REQUIRE(event != 0);
        const std::vector<int> counts = count_plays(pick_order(context.get(), event, 300));
        REQUIRE(counts.size() == 5);
        CHECK(counts[4] == 0);
        // Each variant of the list plays.
        CHECK(counts[0] > 0);
        CHECK(counts[1] > 0);
    }
}

TEST_CASE("variant pick random_no_repeat with one variant plays that variant") {
    TestHost host;
    add_level_variants(host);
    const TestContext context(seeded(host, 1));
    REQUIRE(context.ok());
    const rkau_event_id event =
        load_event(context.get(), host,
                   "[events.step]\npick = 'random_no_repeat'\nsounds = ['v2.wav']\n", "step");
    REQUIRE(event != 0);
    CHECK((pick_order(context.get(), event, 4) == std::vector<int>{2, 2, 2, 2}));
}

TEST_CASE("variant pick sequence plays the variants in file order, then again") {
    TestHost host;
    add_level_variants(host);
    const TestContext context(seeded(host, 5));
    REQUIRE(context.ok());
    const rkau_event_id event = load_event(
        context.get(), host,
        "[events.step]\npick = 'sequence'\nsounds = ['v2.wav', 'v0.wav', 'v3.wav']\n", "step");
    REQUIRE(event != 0);
    CHECK((pick_order(context.get(), event, 7) == std::vector<int>{2, 0, 3, 2, 0, 3, 2}));
}

TEST_CASE("variant pick with seed 0 uses a fixed default seed, and other seeds differ") {
    const auto order_with_seed = [](std::uint64_t seed) {
        TestHost host;
        add_level_variants(host);
        const TestContext context(seeded(host, seed));
        const rkau_event_id event =
            load_event(context.get(), host, "[events.step]\n" + std::string(four_variants), "step");
        return pick_order(context.get(), event, 12);
    };
    CHECK((order_with_seed(0) == std::vector<int>{1, 2, 0, 1, 3, 3, 1, 0, 2, 1, 0, 2}));
    CHECK((order_with_seed(7) == std::vector<int>{2, 0, 3, 3, 2, 0, 2, 1, 3, 2, 1, 2}));
}

TEST_CASE("variant pick leaves out a variant whose sound file is missing") {
    TestHost host;
    add_level_variants(host);
    const TestContext context(seeded(host, 5));
    REQUIRE(context.ok());
    const rkau_event_id event = load_event(
        context.get(), host,
        "[events.step]\npick = 'sequence'\nsounds = ['v0.wav', 'gone.wav', 'v3.wav']\n", "step");
    REQUIRE(event != 0);
    CHECK(host.diagnostics.text() ==
          "warning events.toml:3:21 the host cannot give the sound file 'gone.wav'\n");
    CHECK((pick_order(context.get(), event, 4) == std::vector<int>{0, 3, 0, 3}));
}

TEST_CASE("event play of a 44.1 kHz file at 48 kHz resamples it as the golden, at each pitch") {
    struct Case {
        const char* toml;
        const char* golden;
        std::uint32_t frames;
    };
    for (const Case& test : {
             Case{.toml = "", .golden = "event_resample_44k", .frames = 5280},
             Case{.toml = "pitch_semitones = 12\n", .golden = "event_pitch_up_44k", .frames = 2880},
             Case{
                 .toml = "pitch_semitones = -12\n",
                 .golden = "event_pitch_down_44k",
                 .frames = 10080,
             },
         }) {
        TestHost host;
        host.files.add("tone.wav", fixture("input_tone_44k_float_mono.wav"));
        const TestContext context(seeded(host, 0));
        REQUIRE(context.ok());
        const rkau_event_id event =
            load_event(context.get(), host,
                       std::string("[events.tone]\nsounds = ['tone.wav']\n") + test.toml, "tone");
        REQUIRE(event != 0);
        REQUIRE(rkau_event_play(context.get(), event, nullptr) == RKAU_OK);
        rkau_context_update(context.get(), 0.0F);
        CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, test.golden,
                                 render(context.get(), test.frames)));
    }
}

TEST_CASE("event play with random variants, volume and pitch and a fixed seed renders the golden") {
    TestHost host;
    for (int index = 0; index < 3; ++index) {
        const std::string name = "step_" + std::to_string(index) + ".wav";
        host.files.add(name, fixture("input_step_" + std::to_string(index) + "_44k.wav"));
    }
    const TestContext context(seeded(host, 2024));
    REQUIRE(context.ok());
    const rkau_event_id event = load_event(context.get(), host,
                                           "[events.step]\n"
                                           "sounds = ['step_0.wav', 'step_1.wav', 'step_2.wav']\n"
                                           "volume_db = [-6, 0]\n"
                                           "pitch_semitones = [-3, 3]\n",
                                           "step");
    REQUIRE(event != 0);
    WavAudio audio{
        .sample_rate = rakit::test::default_sample_rate,
        .channel_count = 2,
        .samples = {},
    };
    for (int play = 0; play < 8; ++play) {
        REQUIRE(rkau_event_play(context.get(), event, nullptr) == RKAU_OK);
        rkau_context_update(context.get(), 0.05F);
        const WavAudio part = render(context.get(), 2400);
        audio.samples.insert(audio.samples.end(), part.samples.begin(), part.samples.end());
    }
    const WavAudio tail = render(context.get(), 1200);
    audio.samples.insert(audio.samples.end(), tail.samples.begin(), tail.samples.end());
    CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "event_variants_seed_2024", audio));
}

TEST_CASE("event play keeps the random volume inside its range and draws a new one each time") {
    TestHost host;
    host.files.add("half.wav", level_wav(0.5));
    const TestContext context(seeded(host, 31));
    REQUIRE(context.ok());
    const rkau_event_id event = load_event(
        context.get(), host, "[events.a]\nsounds = ['half.wav']\nvolume_db = [-12, -3]\n", "a");
    REQUIRE(event != 0);
    // -12 dB and -3 dB of 0.5.
    const float quietest = 0.5F * 0.25118864F;
    const float loudest = 0.5F * 0.70794578F;
    float lowest = 1.0F;
    float highest = 0.0F;
    for (int play = 0; play < 200; ++play) {
        const float level = play_level(context.get(), event);
        CHECK(level >= quietest * 0.99999F);
        CHECK(level <= loudest * 1.00001F);
        lowest = std::fmin(lowest, level);
        highest = std::fmax(highest, level);
    }
    // 200 draws cover most of the range.
    CHECK(lowest < 0.5F * 0.2818383F);
    CHECK(highest > 0.5F * 0.6309573F);
}

TEST_CASE("event play keeps the random pitch inside its range and draws a new one each time") {
    TestHost host;
    host.files.add("half.wav", level_wav(0.5));
    const TestContext context(seeded(host, 31));
    REQUIRE(context.ok());
    const rkau_event_id event =
        load_event(context.get(), host,
                   "[events.a]\nsounds = ['half.wav']\npitch_semitones = [-12, 12]\n", "a");
    REQUIRE(event != 0);
    // The sound has 480 frames, so it lasts 480 / ratio output frames: from
    // 240 (+12 semitones) to 960 (-12 semitones).
    std::size_t shortest = 100000;
    std::size_t longest = 0;
    for (int play = 0; play < 200; ++play) {
        REQUIRE(rkau_event_play(context.get(), event, nullptr) == RKAU_OK);
        rkau_context_update(context.get(), 0.0F);
        const WavAudio audio = render(context.get(), 1200);
        rkau_context_update(context.get(), 0.0F);
        std::size_t loud = 0;
        for (std::size_t frame = 0; frame < 1200; ++frame) {
            if (audio.samples[frame * 2] > 0.25F) {
                ++loud;
            }
        }
        CHECK(loud >= 240);
        CHECK(loud <= 961);
        shortest = std::min(shortest, loud);
        longest = std::max(longest, loud);
    }
    CHECK(shortest < 270);
    CHECK(longest > 900);
}

namespace {

// Plays `event` and renders `frames` frames after the next update.
WavAudio play_and_render(rkau_context* context, rkau_event_id event, std::uint32_t frames,
                         rkau_instance* out_instance = nullptr) {
    rkau_event_play(context, event, out_instance);
    rkau_context_update(context, 0.0F);
    return render(context, frames);
}

bool near(float actual, float expected) {
    return std::fabs(actual - expected) < 1e-6F;
}

// The largest change between two frames of the left channel.
float largest_step(const WavAudio& audio) {
    float largest = 0.0F;
    for (std::size_t index = 2; index < audio.samples.size(); index += 2) {
        largest = std::fmax(largest, std::fabs(audio.samples[index] - audio.samples[index - 2]));
    }
    return largest;
}

} // namespace

TEST_CASE("event fade_in raises the volume in a straight line from silence") {
    TestHost host;
    host.files.add("half.wav", level_wav(0.5, 4800));
    const TestContext context(seeded(host, 0));
    REQUIRE(context.ok());
    const rkau_event_id event =
        load_event(context.get(), host, "[events.a]\nsounds = ['half.wav']\nfade_in = 0.01\n", "a");
    REQUIRE(event != 0);
    const WavAudio audio = play_and_render(context.get(), event, 960);
    // 480 frames of fade: frame k has 0.5 (k + 1) / 480.
    CHECK(near(audio.samples[0], 0.5F / 480.0F));
    CHECK(near(audio.samples[std::size_t{2} * 239], 0.25F));
    CHECK(near(audio.samples[std::size_t{2} * 479], 0.5F));
    CHECK(near(audio.samples[std::size_t{2} * 959], 0.5F));
    CHECK(largest_step(audio) < 0.0011F);
}

TEST_CASE("instance stop with RKAU_FADE_EVENT uses the fade_out of the event") {
    TestHost host;
    host.files.add("half.wav", level_wav(0.5, 4800));
    const TestContext context(seeded(host, 0));
    REQUIRE(context.ok());
    const rkau_event_id event = load_event(
        context.get(), host, "[events.a]\nsounds = ['half.wav']\nfade_out = 0.005\n", "a");
    REQUIRE(event != 0);
    rkau_instance instance = 0;
    CHECK(near(play_and_render(context.get(), event, 480, &instance).samples[0], 0.5F));
    REQUIRE(rkau_instance_stop(context.get(), instance, RKAU_FADE_EVENT) == RKAU_OK);
    rkau_context_update(context.get(), 0.0F);
    const WavAudio audio = render(context.get(), 480);
    // 240 frames of fade: frame k has 0.5 (239 - k) / 240, then silence.
    CHECK(near(audio.samples[0], 0.5F * 239.0F / 240.0F));
    CHECK(near(audio.samples[std::size_t{2} * 119], 0.25F));
    CHECK(audio.samples[std::size_t{2} * 239] == 0.0F);
    CHECK(audio.samples[std::size_t{2} * 300] == 0.0F);
    // A stop with a fade of 0 still stops at once.
    rkau_instance second = 0;
    play_and_render(context.get(), event, 10, &second);
    REQUIRE(rkau_instance_stop(context.get(), second, 0.0F) == RKAU_OK);
    rkau_context_update(context.get(), 0.0F);
    CHECK(render(context.get(), 10).samples[0] == 0.0F);
}

TEST_CASE("instance stop with RKAU_FADE_EVENT and no fade_out stops at once") {
    TestHost host;
    host.files.add("half.wav", level_wav(0.5, 4800));
    const TestContext context(seeded(host, 0));
    REQUIRE(context.ok());
    const rkau_event_id event =
        load_event(context.get(), host, "[events.a]\nsounds = ['half.wav']\n", "a");
    rkau_instance instance = 0;
    play_and_render(context.get(), event, 10, &instance);
    REQUIRE(rkau_instance_stop(context.get(), instance, RKAU_FADE_EVENT) == RKAU_OK);
    rkau_context_update(context.get(), 0.0F);
    CHECK(render(context.get(), 10).samples[0] == 0.0F);
}

TEST_CASE("event loop plays the variant again with no gap until a stop") {
    TestHost host;
    // 10 periods of 1000 Hz in 480 frames, so the loop joins smoothly.
    host.files.add("tone.wav", rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32},
                                                     rakit::test::sine(480, 1, 1000.0, 0.5)));
    const TestContext context(seeded(host, 0));
    REQUIRE(context.ok());
    const rkau_event_id event =
        load_event(context.get(), host, "[events.a]\nsounds = ['tone.wav']\nloop = true\n", "a");
    rkau_instance instance = 0;
    const WavAudio audio = play_and_render(context.get(), event, 4800, &instance);
    const std::vector<double> period = rakit::test::sine(480, 1, 1000.0, 0.5);
    int wrong = 0;
    for (std::size_t frame = 0; frame < 4800; ++frame) {
        if (!near(audio.samples[frame * 2], static_cast<float>(period[frame % 480]))) {
            ++wrong;
        }
    }
    CHECK(wrong == 0);
    rkau_context_update(context.get(), 0.0F);
    CHECK(std::fabs(render(context.get(), 480).samples[std::size_t{2} * 12]) > 0.4F);
    REQUIRE(rkau_instance_stop(context.get(), instance, 0.0F) == RKAU_OK);
    rkau_context_update(context.get(), 0.0F);
    CHECK(render(context.get(), 10).samples[0] == 0.0F);
}

TEST_CASE("event loop of a resampled variant has no click where it joins") {
    TestHost host;
    // 4410 frames of 1000 Hz at 44.1 kHz hold 100 whole periods.
    host.files.add("tone.wav", rakit::test::make_wav(
                                   WavSpec{.encoding = WavEncoding::float32, .sample_rate = 44100},
                                   rakit::test::sine(4410, 1, 1000.0, 0.5, 44100)));
    const TestContext context(seeded(host, 0));
    REQUIRE(context.ok());
    const rkau_event_id event =
        load_event(context.get(), host,
                   "[events.a]\nsounds = ['tone.wav']\nloop = true\npitch_semitones = 7\n", "a");
    const WavAudio audio = play_and_render(context.get(), event, 48000);
    // The steepest step of a 1000 Hz tone at amplitude 0.5, a fifth up
    // (1498 Hz): 2 pi 1498 / 48000 x 0.5 = 0.098.
    CHECK(largest_step(audio) < 0.1F);
    CHECK(std::fabs(audio.samples[std::size_t{2} * 47990]) +
              std::fabs(audio.samples[std::size_t{2} * 47995]) >
          0.0F);
}

TEST_CASE("a stop that comes before the first frame of a fade in fades from silence") {
    TestHost host;
    host.files.add("half.wav", level_wav(0.5, 4800));
    const TestContext context(seeded(host, 0));
    REQUIRE(context.ok());
    const rkau_event_id event =
        load_event(context.get(), host, "[events.a]\nsounds = ['half.wav']\nfade_in = 1\n", "a");
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), event, &instance) == RKAU_OK);
    rkau_context_update(context.get(), 0.0F);
    // The start and the stop reach the mixer in the same block.
    REQUIRE(rkau_instance_stop(context.get(), instance, 0.01F) == RKAU_OK);
    rkau_context_update(context.get(), 0.0F);
    const WavAudio audio = render(context.get(), 480);
    CHECK(std::fabs(audio.samples[0]) < 1e-6F);
    CHECK(std::fabs(audio.samples[std::size_t{2} * 240]) < 1e-6F);
}

TEST_CASE("event loop of a sound shorter than one step of the play position keeps playing") {
    TestHost host;
    // 2 frames; at +24 semitones one step is 4 frames.
    host.files.add("pair.wav", rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32},
                                                     std::vector<double>{0.5, 0.25}));
    const TestContext context(seeded(host, 0));
    REQUIRE(context.ok());
    const rkau_event_id event =
        load_event(context.get(), host,
                   "[events.a]\nsounds = ['pair.wav']\nloop = true\npitch_semitones = 24\n", "a");
    const WavAudio audio = play_and_render(context.get(), event, 100);
    // Each step lands on frame 0 of the loop again.
    for (std::size_t frame = 0; frame < 100; frame += 33) {
        CHECK(audio.samples[frame * 2] == 0.5F);
    }
}
