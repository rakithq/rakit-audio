// Tests of the mono output through the C API (rkau_context_set_mono).
#include "global_new_counter.hpp"
#include "golden_wav.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_test.hpp"
#include "reload_support.hpp"
#include "wav_bytes.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::change_file;
using rakit::test::count_differences;
using rakit::test::gain_of;
using rakit::test::game_frame;
using rakit::test::matches_golden_wav;
using rakit::test::MixContext;
using rakit::test::near;
using rakit::test::WavAudio;
using rakit::test::WavEncoding;
using rakit::test::WavSpec;

namespace {

// The ramp of the switch: 20 ms at 48 kHz.
constexpr std::size_t mono_ramp_frames = 960;

// `frames` stereo frames with the samples `left` and `right`.
std::vector<float> stereo(std::size_t frames, float left, float right) {
    std::vector<float> samples;
    samples.reserve(2 * frames);
    for (std::size_t frame = 0; frame < frames; ++frame) {
        samples.push_back(left);
        samples.push_back(right);
    }
    return samples;
}

// Loads the event "wide", whose stereo sound plays 0.75 on the left and 0.25
// on the right for 10 s.
void load_wide(MixContext& context) {
    const std::vector<float> samples = stereo(480000, 0.75F, 0.25F);
    context.host.files.add(
        "wide.wav",
        rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32, .channel_count = 2},
                              std::vector<double>(samples.begin(), samples.end())));
    REQUIRE(context.load_events("[events.wide]\nsounds = ['wide.wav']\n", "wide.toml") == RKAU_OK);
}

void set_mono(const MixContext& context, std::uint32_t mono) {
    REQUIRE(rkau_context_set_mono(context.get(), mono) == RKAU_OK);
}

// Turns mono on and renders until its ramp ended.
void settle_mono(const MixContext& context) {
    set_mono(context, 1);
    context.update();
    context.skip(mono_ramp_frames);
}

// A test effect that writes one level to each channel, so that a test can put
// a signal on each speaker.
struct SpeakerLevels {
    std::array<float, 8> levels{};
    std::uint32_t channel_count = 0;

    static rkau_result create(void* user_data, std::uint32_t /*sample_rate*/,
                              std::uint32_t channel_count, const float* /*settings*/,
                              const rkau_plugin_memory* /*memory*/, void** out_effect) {
        static_cast<SpeakerLevels*>(user_data)->channel_count = channel_count;
        *out_effect = user_data;
        return RKAU_OK;
    }
    static void process(void* user_data, void* /*effect*/, float* frames,
                        std::uint32_t frame_count) {
        const auto* self = static_cast<const SpeakerLevels*>(user_data);
        for (std::size_t frame = 0; frame < frame_count; ++frame) {
            std::copy_n(self->levels.begin(), self->channel_count,
                        frames + (frame * self->channel_count));
        }
    }
    static void destroy(void* /*user_data*/, void* /*effect*/,
                        const rkau_plugin_memory* /*memory*/) {}

    // Loads a mix with this effect on the master bus, and `more` in the mix.
    void load(MixContext& context, std::string_view more = "") {
        const std::string_view name = "speakers";
        rkau_effect_desc desc{};
        desc.struct_size = sizeof(desc);
        desc.name = name.data();
        desc.name_length = name.size();
        desc.user_data = this;
        desc.create = &SpeakerLevels::create;
        desc.process = &SpeakerLevels::process;
        desc.destroy = &SpeakerLevels::destroy;
        REQUIRE(rkau_effect_register(context.get(), &desc) == RKAU_OK);
        REQUIRE(context.load_mix("[[bus.master.effects]]\ntype = 'speakers'\n" +
                                 std::string(more)) == RKAU_OK);
    }
};

// The last frame of the output 40 ms after an update, which is longer than
// each ramp.
std::vector<float> settled_frame(const MixContext& context) {
    context.update(0.01F);
    const std::vector<float> samples = context.render(4 * game_frame);
    return {samples.end() - context.channel_count, samples.end()};
}

} // namespace

TEST_CASE("mono output plays half of left and right on both speakers") {
    MixContext context;
    load_wide(context);
    REQUIRE(context.play("wide") != 0);
    context.update();
    context.skip(1000);
    set_mono(context, 1);
    // The switch applies at the next update.
    CHECK(context.render(1000) == stereo(1000, 0.75F, 0.25F));
    context.update();
    context.skip(mono_ramp_frames);
    CHECK(context.render(1000) == stereo(1000, 0.5F, 0.5F));
}

TEST_CASE("mono output comes and goes in a straight line over 20 ms") {
    MixContext context;
    load_wide(context);
    REQUIRE(context.play("wide") != 0);
    context.update();
    context.skip(1000);
    std::vector<float> expected;
    for (std::size_t frame = 0; frame < mono_ramp_frames; ++frame) {
        const float part = static_cast<float>(frame + 1) / static_cast<float>(mono_ramp_frames);
        expected.push_back(0.75F - (0.25F * part));
        expected.push_back(0.25F + (0.25F * part));
    }
    set_mono(context, 1);
    context.update();
    CHECK(count_differences(context.render(mono_ramp_frames), expected, 1e-6F) == 0);
    CHECK(context.render(100) == stereo(100, 0.5F, 0.5F));
    set_mono(context, 0);
    context.update();
    for (std::size_t frame = 0; frame < mono_ramp_frames; ++frame) {
        const float part = static_cast<float>(frame + 1) / static_cast<float>(mono_ramp_frames);
        expected[2 * frame] = 0.5F + (0.25F * part);
        expected[(2 * frame) + 1] = 0.5F - (0.25F * part);
    }
    CHECK(count_differences(context.render(mono_ramp_frames), expected, 1e-6F) == 0);
    // Off means that the output is as it was, sample for sample.
    CHECK(context.render(1000) == stereo(1000, 0.75F, 0.25F));
}

TEST_CASE("mono output that turns off in its ramp goes back from where it is") {
    MixContext context;
    load_wide(context);
    REQUIRE(context.play("wide") != 0);
    context.update();
    context.skip(1000);
    set_mono(context, 1);
    context.update();
    const std::vector<float> first = context.render(100);
    set_mono(context, 0);
    context.update();
    const std::vector<float> back = context.render(200);
    CHECK(near(static_cast<double>(first[198]), 0.75 - (0.25 * 100.0 / 960.0)));
    CHECK(near(static_cast<double>(back[0]), 0.75 - (0.25 * 99.0 / 960.0)));
    CHECK(std::vector<float>(back.begin() + 200, back.end()) == stereo(100, 0.75F, 0.25F));
}

TEST_CASE("mono output uses the last value before an update") {
    MixContext context;
    load_wide(context);
    REQUIRE(context.play("wide") != 0);
    set_mono(context, 1);
    set_mono(context, 0);
    context.update();
    CHECK(context.render(1000) == stereo(1000, 0.75F, 0.25F));
}

TEST_CASE("mono output of 5.1 mixes all speakers but the low frequency channel") {
    MixContext context(6);
    SpeakerLevels speakers{.levels = {0.1F, 0.2F, 0.05F, 0.4F, 0.15F, 0.3F}};
    speakers.load(context);
    const std::vector<float> all{0.1F, 0.2F, 0.05F, 0.4F, 0.15F, 0.3F};
    CHECK(settled_frame(context) == all);
    set_mono(context, 1);
    const std::vector<float> expected{0.4F, 0.4F, 0.0F, 0.4F, 0.0F, 0.0F};
    CHECK(count_differences(settled_frame(context), expected, 1e-6F) == 0);
}

TEST_CASE("mono output of 7.1 mixes all speakers but the low frequency channel") {
    MixContext context(8);
    SpeakerLevels speakers{.levels = {0.1F, 0.2F, 0.05F, 0.3F, 0.15F, 0.3F, 0.05F, 0.15F}};
    speakers.load(context);
    set_mono(context, 1);
    const std::vector<float> expected{0.5F, 0.5F, 0.0F, 0.3F, 0.0F, 0.0F, 0.0F, 0.0F};
    CHECK(count_differences(settled_frame(context), expected, 1e-6F) == 0);
}

TEST_CASE("the limiter of the master bus keeps the mono output under its ceiling") {
    MixContext context(6);
    // Each speaker is under the ceiling, and their mono mix of 1.5 is not.
    SpeakerLevels speakers{.levels = {0.6F, 0.6F, 0.6F, 0.0F, 0.6F, 0.6F}};
    speakers.load(context, "[bus.master.limiter]\nceiling_db = -1\n");
    CHECK(near(static_cast<double>(settled_frame(context)[0]), 0.6));
    set_mono(context, 1);
    context.update();
    const std::vector<float> samples = context.render(48000);
    const auto ceiling = static_cast<float>(gain_of(-1.0));
    CHECK(std::ranges::all_of(samples, [&](float sample) { return sample <= ceiling + 1e-6F; }));
    CHECK(near(static_cast<double>(samples[samples.size() - 6]), gain_of(-1.0)));
}

TEST_CASE("mono output stays over the first mix and a reload of it") {
    MixContext context;
    load_wide(context);
    REQUIRE(context.play("wide") != 0);
    settle_mono(context);
    REQUIRE(context.load_mix("[bus.sfx]\n") == RKAU_OK);
    context.update();
    CHECK(context.render(1000) == stereo(1000, 0.5F, 0.5F));
    // The output fades out and in for this change, and stays mono.
    REQUIRE(change_file(context, "mix.toml", "[bus.other]\n") == RKAU_OK);
    context.update();
    const std::vector<float> samples = context.render(1000);
    std::size_t differences = 0;
    for (std::size_t sample = 0; sample < samples.size(); sample += 2) {
        differences += samples[sample] == samples[sample + 1] ? 0U : 1U;
    }
    CHECK(differences == 0);
    CHECK(context.render(1000) == stereo(1000, 0.5F, 0.5F));
}

TEST_CASE("mono output rejects bad arguments and changes nothing") {
    MixContext context;
    load_wide(context);
    REQUIRE(context.play("wide") != 0);
    CHECK(rkau_context_set_mono(nullptr, 1) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_context_set_mono(context.get(), 2) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_context_set_mono(context.get(), UINT32_MAX) == RKAU_ERROR_INVALID_ARGUMENT);
    context.update();
    CHECK(context.render(1000) == stereo(1000, 0.75F, 0.25F));
}

TEST_CASE("mono output that finds a full command queue comes at a later update") {
    MixContext context(2, 2);
    load_wide(context);
    REQUIRE(context.load_mix("[bus.a]\n[bus.b]\n") == RKAU_OK);
    REQUIRE(context.play("wide") != 0);
    context.update();
    context.skip(10);
    for (const std::string_view bus : {"a", "b"}) {
        REQUIRE(rkau_bus_set_volume(context.get(), context.bus(bus), 0.5F) == RKAU_OK);
    }
    // These fill the queue, as nothing renders.
    context.update();
    set_mono(context, 1);
    context.update();
    context.skip(mono_ramp_frames);
    CHECK(context.render(10) == stereo(10, 0.75F, 0.25F));
    context.update();
    context.skip(mono_ramp_frames);
    CHECK(context.render(1000) == stereo(1000, 0.5F, 0.5F));
}

TEST_CASE("mono output that the game sets again in each frame leaves the queue free") {
    MixContext context(2, 1);
    load_wide(context);
    REQUIRE(context.play("wide") != 0);
    for (int frame = 0; frame < 4; ++frame) {
        set_mono(context, 1);
        context.update();
        context.skip(game_frame);
    }
    CHECK(context.render(1000) == stereo(1000, 0.5F, 0.5F));
}

TEST_CASE("mono output does not allocate") {
    MixContext context;
    load_wide(context);
    REQUIRE(context.play("wide") != 0);
    context.update();
    std::vector<float> samples(std::size_t{2} * game_frame);
    const std::size_t host_allocations = context.host.allocator.total_allocations();
    const std::size_t heap_allocations = rakit::test::global_new_calls();
    set_mono(context, 1);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    rkau_context_render(context.get(), samples.data(), game_frame);
    CHECK(context.host.allocator.total_allocations() == host_allocations);
    CHECK(rakit::test::global_new_calls() == heap_allocations);
}

TEST_CASE("mono output shows in the debug levels of the master bus") {
    MixContext context;
    load_wide(context);
    rkau_debug_desc debug{};
    debug.struct_size = sizeof(debug);
    debug.flags = RKAU_DEBUG_BUS_LEVELS;
    REQUIRE(rkau_debug_enable(context.get(), &debug) == RKAU_OK);
    REQUIRE(context.play("wide") != 0);
    settle_mono(context);
    context.skip(48000);
    rkau_debug_bus_levels levels{};
    levels.struct_size = sizeof(levels);
    REQUIRE(rkau_debug_get_bus_levels(context.get(), 1, &levels) == RKAU_OK);
    CHECK(levels.peak[0] == 0.5F);
    CHECK(levels.peak[1] == 0.5F);
}

TEST_CASE("mono output on and off for a sound on the left (golden)") {
    MixContext context;
    const std::vector<double> tone = rakit::test::sine(9600, 1, 1000.0, 0.5);
    std::vector<double> left;
    for (const double sample : tone) {
        left.push_back(sample);
        left.push_back(0.0);
    }
    context.host.files.add(
        "left.wav",
        rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32, .channel_count = 2}, left));
    REQUIRE(context.load_events("[events.left]\nsounds = ['left.wav']\n") == RKAU_OK);
    REQUIRE(context.play("left") != 0);
    WavAudio audio{.sample_rate = 48000, .channel_count = 2, .samples = {}};
    const auto add = [&](std::size_t frames) {
        context.update();
        const std::vector<float> samples = context.render(frames);
        audio.samples.insert(audio.samples.end(), samples.begin(), samples.end());
    };
    add(3000);
    set_mono(context, 1);
    add(3000);
    set_mono(context, 0);
    add(3600);
    CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "mono_on_off", audio));
}
