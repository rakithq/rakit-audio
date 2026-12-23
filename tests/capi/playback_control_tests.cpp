// Tests of the playback control through the C API: the player volume of a
// bus, the stop of a bus, and the pause of one instance.
#include "global_new_counter.hpp"
#include "golden_wav.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_test.hpp"
#include "reload_support.hpp"
#include "test_host.hpp"
#include "wav_bytes.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::bus_ramp_frames;
using rakit::test::change_file;
using rakit::test::constant_wav;
using rakit::test::count_differences;
using rakit::test::gain_of;
using rakit::test::game_frame;
using rakit::test::matches_golden_wav;
using rakit::test::MixContext;
using rakit::test::near;
using rakit::test::ramp_at;
using rakit::test::TestHost;
using rakit::test::WavAudio;

namespace {

// The ramp of a player volume: 20 ms at 48 kHz.
constexpr std::size_t volume_ramp_frames = 960;

// Loads `mix` and events whose sounds play a constant value for 10 s, so that
// the output is a gain: "one" on the bus sfx and "deep" on the bus steps play
// 1, and "line" on the bus dialog plays silence. "ramp" on the bus sfx tells
// its play position. An event whose bus is not in `mix` plays on master.
void load(MixContext& context, std::string_view mix) {
    context.host.files.add("one.wav", constant_wav(1.0, 480000));
    context.host.files.add("zero.wav", constant_wav(0.0, 480000));
    if (!mix.empty()) {
        REQUIRE(context.load_mix(mix) == RKAU_OK);
    }
    REQUIRE(context.load_events("[events.one]\nsounds = ['one.wav']\nbus = 'sfx'\n"
                                "[events.deep]\nsounds = ['one.wav']\nbus = 'steps'\n"
                                "[events.line]\nsounds = ['zero.wav']\nbus = 'dialog'\n"
                                "[events.ramp]\nsounds = ['ramp.wav']\nbus = 'sfx'\n") == RKAU_OK);
}

rkau_result set_volume(const MixContext& context, std::string_view bus, float volume) {
    return rkau_bus_set_volume(context.get(), context.bus(bus), volume);
}

rkau_result stop_all(const MixContext& context, std::string_view bus, float fade_seconds) {
    return rkau_bus_stop_all(context.get(), context.bus(bus), fade_seconds);
}

rkau_result set_paused(const MixContext& context, rkau_instance instance, std::uint32_t paused) {
    return rkau_instance_set_paused(context.get(), instance, paused);
}

void pause(const MixContext& context, rkau_instance instance) {
    REQUIRE(set_paused(context, instance, 1) == RKAU_OK);
}

void resume(const MixContext& context, rkau_instance instance) {
    REQUIRE(set_paused(context, instance, 0) == RKAU_OK);
}

void pause_bus(const MixContext& context, rkau_bus_id bus) {
    REQUIRE(rkau_bus_set_paused(context.get(), bus, 1) == RKAU_OK);
}

void resume_bus(const MixContext& context, rkau_bus_id bus) {
    REQUIRE(rkau_bus_set_paused(context.get(), bus, 0) == RKAU_OK);
}

// The left channel of ramp.wav from frame `first` on, with the ramp in of a
// resume.
std::vector<float> resumed_ramp(std::size_t first, std::size_t frames) {
    std::vector<float> expected(frames);
    for (std::size_t frame = 0; frame < frames; ++frame) {
        expected[frame] =
            ramp_at(first + frame) *
            std::min(static_cast<float>(frame + 1) / static_cast<float>(bus_ramp_frames), 1.0F);
    }
    return expected;
}

bool is_silent(const std::vector<float>& samples) {
    return std::ranges::all_of(samples, [](float sample) { return sample == 0.0F; });
}

// The largest change from one sample to the next, with `start` before the
// first one.
float largest_step(float start, const std::vector<float>& samples) {
    float largest = 0.0F;
    float last = start;
    for (const float sample : samples) {
        largest = std::max(largest, std::abs(sample - last));
        last = sample;
    }
    return largest;
}

// The level of the output after an update and 40 ms, which is longer than
// each ramp.
double settled_level(const MixContext& context) {
    context.update(0.01F);
    return static_cast<double>(context.render_left(4 * game_frame).back());
}

rkau_debug_bus_levels levels_of(const MixContext& context, rkau_bus_id bus) {
    rkau_debug_bus_levels levels{};
    levels.struct_size = sizeof(levels);
    CHECK(rkau_debug_get_bus_levels(context.get(), bus, &levels) == RKAU_OK);
    return levels;
}

rkau_instance_state state_of(const MixContext& context, rkau_instance instance) {
    rkau_instance_state state = RKAU_INSTANCE_STATE_ENDED;
    CHECK(rkau_instance_get_state(context.get(), instance, &state) == RKAU_OK);
    return state;
}

bool has_ended(const MixContext& context, rkau_instance instance) {
    return state_of(context, instance) == RKAU_INSTANCE_STATE_ENDED;
}

} // namespace

TEST_CASE("player volume of a bus ramps over 20 ms from the next update") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    REQUIRE(context.play("one") != 0);
    context.update();
    context.skip(1000);
    REQUIRE(set_volume(context, "sfx", 0.25F) == RKAU_OK);
    CHECK(context.render_left(100) == std::vector<float>(100, 1.0F));
    context.update();
    std::vector<float> expected(1200, 0.25F);
    for (std::size_t frame = 0; frame < volume_ramp_frames; ++frame) {
        expected[frame] =
            1.0F - (0.75F * static_cast<float>(frame + 1) / static_cast<float>(volume_ramp_frames));
    }
    CHECK(count_differences(context.render_left(expected.size()), expected, 1e-5F) == 0);
}

TEST_CASE("player volume down and up of a tone (golden)") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    REQUIRE(context.load_events("[events.tone]\nsounds = ['tone.wav']\nbus = 'sfx'\n",
                                "tone.toml") == RKAU_OK);
    REQUIRE(context.play("tone") != 0);
    WavAudio audio{.sample_rate = 48000, .channel_count = 2, .samples = {}};
    const auto add = [&](std::size_t frames) {
        context.update();
        const std::vector<float> samples = context.render(frames);
        audio.samples.insert(audio.samples.end(), samples.begin(), samples.end());
    };
    add(3000);
    REQUIRE(set_volume(context, "sfx", 0.25F) == RKAU_OK);
    add(3000);
    REQUIRE(set_volume(context, "sfx", 1.0F) == RKAU_OK);
    add(3600);
    CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "control_player_volume", audio));
}

TEST_CASE("player volume of a parent works on its children, and other buses keep their level") {
    MixContext context;
    load(context, "[bus.sfx]\n[bus.steps]\nparent = 'sfx'\n[bus.other]\n");
    REQUIRE(context.play("deep") != 0);
    context.update();
    REQUIRE(set_volume(context, "other", 0.0F) == RKAU_OK);
    CHECK(near(settled_level(context), 1.0));
    REQUIRE(set_volume(context, "sfx", 0.5F) == RKAU_OK);
    CHECK(near(settled_level(context), 0.5));
    REQUIRE(set_volume(context, "steps", 0.5F) == RKAU_OK);
    CHECK(near(settled_level(context), 0.25));
    REQUIRE(set_volume(context, "master", 0.5F) == RKAU_OK);
    CHECK(near(settled_level(context), 0.125));
}

TEST_CASE("player volume multiplies the volume of the mix file, a snapshot and the ducking") {
    MixContext context;
    load(context, "[bus.sfx]\nvolume_db = -6\n[bus.dialog]\n"
                  "[[ducking]]\nwhen = 'dialog'\ntarget = 'sfx'\namount_db = 12\n"
                  "attack_ms = 0\nrelease_ms = 0\n"
                  "[snapshot.cave]\nfade_ms = 0\n[snapshot.cave.bus.sfx]\nvolume_db = -20\n");
    REQUIRE(context.play("one") != 0);
    REQUIRE(set_volume(context, "sfx", 0.5F) == RKAU_OK);
    CHECK(near(settled_level(context), 0.5 * gain_of(-6.0)));
    const rkau_instance line = context.play("line");
    REQUIRE(line != 0);
    CHECK(near(settled_level(context), 0.5 * gain_of(-6.0) * gain_of(-12.0)));
    REQUIRE(rkau_instance_stop(context.get(), line, 0.0F) == RKAU_OK);
    context.update();
    context.skip(1000);
    static_cast<void>(settled_level(context));
    rkau_snapshot_id cave = 0;
    REQUIRE(rkau_snapshot_find(context.get(), "cave", 4, &cave) == RKAU_OK);
    REQUIRE(rkau_snapshot_set_active(context.get(), cave, 1) == RKAU_OK);
    CHECK(near(settled_level(context), 0.5 * gain_of(-20.0)));
    REQUIRE(set_volume(context, "sfx", 1.0F) == RKAU_OK);
    CHECK(near(settled_level(context), gain_of(-20.0)));
}

TEST_CASE("player volume 0 makes the sounds of the bus virtual, and they play on") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    const rkau_instance ramp = context.play("ramp");
    REQUIRE(ramp != 0);
    context.update();
    context.skip(1000);
    REQUIRE(set_volume(context, "sfx", 0.0F) == RKAU_OK);
    context.update();
    context.skip(1000);
    context.update();
    CHECK(state_of(context, ramp) == RKAU_INSTANCE_STATE_VIRTUAL);
    CHECK(std::ranges::max(context.render_left(1000)) == 0.0F);
    REQUIRE(set_volume(context, "sfx", 1.0F) == RKAU_OK);
    context.update();
    const std::vector<float> samples = context.render_left(1000);
    CHECK(state_of(context, ramp) == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(near(static_cast<double>(samples.back()), static_cast<double>(ramp_at(3999))));
}

TEST_CASE("player volume of master before the mix load stays after it") {
    MixContext context;
    load(context, "");
    REQUIRE(context.play("one") != 0);
    REQUIRE(set_volume(context, "master", 0.5F) == RKAU_OK);
    CHECK(near(settled_level(context), 0.5));
    REQUIRE(context.load_mix("[bus.sfx]\n[bus.master]\nvolume_db = -20\n") == RKAU_OK);
    CHECK(near(settled_level(context), 0.5 * gain_of(-20.0)));
    REQUIRE(set_volume(context, "master", 1.0F) == RKAU_OK);
    CHECK(near(settled_level(context), gain_of(-20.0)));
}

TEST_CASE("player volume stays over a mix reload with a new bus order and a new volume") {
    MixContext context;
    load(context, "[bus.sfx]\n[bus.steps]\n");
    REQUIRE(context.play("one") != 0);
    REQUIRE(set_volume(context, "sfx", 0.5F) == RKAU_OK);
    CHECK(near(settled_level(context), 0.5));
    REQUIRE(change_file(context, "mix.toml",
                        "[bus.steps]\n[bus.new]\n[bus.sfx]\nvolume_db = -20\n") == RKAU_OK);
    // From the first frame: the player volume has no jump up at the reload.
    context.update();
    CHECK(std::ranges::max(context.render_left(960)) <= 0.5F + 1e-5F);
    CHECK(near(settled_level(context), 0.5 * gain_of(-20.0)));
}

TEST_CASE("player volume that changes in the update of the mix load moves with no jump") {
    MixContext context;
    load(context, "");
    REQUIRE(context.play("one") != 0);
    context.update();
    context.skip(1000);
    REQUIRE(set_volume(context, "master", 0.5F) == RKAU_OK);
    REQUIRE(context.load_mix("[bus.sfx]\n") == RKAU_OK);
    context.update();
    const std::vector<float> samples = context.render_left(1000);
    CHECK(largest_step(1.0F, samples) <= 1.0F / static_cast<float>(bus_ramp_frames));
    CHECK(near(static_cast<double>(samples.back()), 0.5));
}

TEST_CASE("player volume that changes in the update of a mix reload moves with no jump") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    REQUIRE(context.play("one") != 0);
    context.update();
    context.skip(1000);
    REQUIRE(set_volume(context, "sfx", 0.5F) == RKAU_OK);
    REQUIRE(change_file(context, "mix.toml", "[bus.new]\n[bus.sfx]\n") == RKAU_OK);
    context.update();
    const std::vector<float> samples = context.render_left(1000);
    CHECK(largest_step(1.0F, samples) <= 1.0F / static_cast<float>(bus_ramp_frames));
    CHECK(near(static_cast<double>(samples.back()), 0.5));
}

TEST_CASE("player volume after a reload with a new bus order can go back to 1") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    REQUIRE(context.play("one") != 0);
    REQUIRE(set_volume(context, "sfx", 0.5F) == RKAU_OK);
    CHECK(near(settled_level(context), 0.5));
    REQUIRE(change_file(context, "mix.toml", "[bus.new]\n[bus.sfx]\n") == RKAU_OK);
    CHECK(near(settled_level(context), 0.5));
    REQUIRE(set_volume(context, "sfx", 1.0F) == RKAU_OK);
    CHECK(near(settled_level(context), 1.0));
}

TEST_CASE("player volume 0 of master without a mix makes the sounds virtual") {
    MixContext context;
    load(context, "");
    const rkau_instance one = context.play("one");
    REQUIRE(set_volume(context, "master", 0.0F) == RKAU_OK);
    static_cast<void>(settled_level(context));
    CHECK(near(settled_level(context), 0.0));
    CHECK(state_of(context, one) == RKAU_INSTANCE_STATE_VIRTUAL);
}

TEST_CASE("player volume of a bus that a reload removes is back with the bus") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    const rkau_bus_id sfx = context.bus("sfx");
    REQUIRE(set_volume(context, "sfx", 0.25F) == RKAU_OK);
    context.update();
    REQUIRE(change_file(context, "mix.toml", "[bus.other]\n") == RKAU_OK);
    const rkau_instance one = context.play("one");
    CHECK(near(settled_level(context), 1.0));
    // A change while the bus is away counts too.
    REQUIRE(rkau_bus_set_volume(context.get(), sfx, 0.5F) == RKAU_OK);
    CHECK(near(settled_level(context), 1.0));
    REQUIRE(change_file(context, "mix.toml", "[bus.other]\n[bus.sfx]\n") == RKAU_OK);
    // The bus starts at its player volume, with no ramp.
    REQUIRE(rkau_instance_stop(context.get(), one, 0.0F) == RKAU_OK);
    REQUIRE(context.play("one") != 0);
    context.update();
    CHECK(context.render_left(1000) == std::vector<float>(1000, 0.5F));
}

TEST_CASE("player volume rejects bad arguments and changes nothing") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    REQUIRE(context.play("one") != 0);
    const rkau_bus_id sfx = context.bus("sfx");
    REQUIRE(rkau_bus_set_volume(context.get(), sfx, 0.5F) == RKAU_OK);
    constexpr float nan = std::numeric_limits<float>::quiet_NaN();
    constexpr float infinity = std::numeric_limits<float>::infinity();
    for (const float volume : {-0.01F, 1.01F, nan, infinity, -infinity}) {
        CHECK(rkau_bus_set_volume(context.get(), sfx, volume) == RKAU_ERROR_INVALID_ARGUMENT);
    }
    // The mix has the buses master and sfx.
    for (const rkau_bus_id bus : {rkau_bus_id{0}, rkau_bus_id{3}, UINT32_MAX}) {
        CHECK(rkau_bus_set_volume(context.get(), bus, 0.0F) == RKAU_ERROR_INVALID_ARGUMENT);
    }
    CHECK(rkau_bus_set_volume(nullptr, sfx, 0.0F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(near(settled_level(context), 0.5));
    // Without a mix, only the master bus has an id.
    const MixContext empty;
    CHECK(rkau_bus_set_volume(empty.get(), 1, 0.5F) == RKAU_OK);
    CHECK(rkau_bus_set_volume(empty.get(), 2, 0.5F) == RKAU_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("player volume works on what the bus sends to another bus") {
    MixContext context;
    load(context, "[bus.hall]\n[bus.sfx]\n[bus.sfx.sends]\nhall = -6\n");
    REQUIRE(context.play("one") != 0);
    CHECK(near(settled_level(context), 1.0 + gain_of(-6.0)));
    REQUIRE(set_volume(context, "sfx", 0.5F) == RKAU_OK);
    CHECK(near(settled_level(context), 0.5 * (1.0 + gain_of(-6.0))));
}

TEST_CASE("player volume of a parent works on what its children send past it") {
    MixContext context;
    load(context, "[bus.hall]\n[bus.dialog]\n[bus.sfx]\n[bus.steps]\nparent = 'sfx'\n"
                  "[bus.steps.sends]\nhall = -6\n[bus.other]\n"
                  "[[ducking]]\nwhen = 'sfx'\ntarget = 'other'\namount_db = 20\n"
                  "attack_ms = 0\nrelease_ms = 0\n");
    REQUIRE(context.load_events("[events.quiet]\nsounds = ['one.wav']\nvolume_db = -20\n"
                                "bus = 'other'\n",
                                "other.toml") == RKAU_OK);
    const rkau_instance deep = context.play("deep");
    context.update();
    context.skip(1000);
    REQUIRE(set_volume(context, "sfx", 0.5F) == RKAU_OK);
    context.update();
    const std::vector<float> samples = context.render_left(1200);
    const float top = 1.0F + static_cast<float>(gain_of(-6.0));
    CHECK(largest_step(top, samples) <= top / static_cast<float>(volume_ramp_frames));
    CHECK(near(static_cast<double>(samples.back()), 0.5 * static_cast<double>(top)));
    // At 0 the bus is silent, so its sounds are virtual and duck no bus.
    REQUIRE(set_volume(context, "sfx", 0.0F) == RKAU_OK);
    REQUIRE(context.play("quiet") != 0);
    static_cast<void>(settled_level(context));
    CHECK(near(settled_level(context), gain_of(-20.0)));
    CHECK(state_of(context, deep) == RKAU_INSTANCE_STATE_VIRTUAL);
}

TEST_CASE("player volume works one time on a send to a bus with the same parent") {
    MixContext context;
    load(context, "[bus.sfx]\n[bus.hall]\nparent = 'sfx'\n[bus.steps]\nparent = 'sfx'\n"
                  "[bus.steps.sends]\nhall = -6\n");
    REQUIRE(context.play("deep") != 0);
    REQUIRE(set_volume(context, "sfx", 0.5F) == RKAU_OK);
    REQUIRE(set_volume(context, "master", 0.5F) == RKAU_OK);
    REQUIRE(set_volume(context, "hall", 0.5F) == RKAU_OK);
    CHECK(near(settled_level(context), 0.25 * (1.0 + (0.5 * gain_of(-6.0)))));
}

TEST_CASE("player volumes that find a full command queue go at a later update") {
    MixContext context(2, 2);
    load(context, "[bus.sfx]\n[bus.a]\n[bus.b]\n[bus.c]\n");
    context.update();
    context.skip(10);
    REQUIRE(context.play("one") != 0);
    context.update();
    context.skip(10);
    for (const std::string_view bus : {"a", "b", "c", "master", "sfx"}) {
        REQUIRE(set_volume(context, bus, 0.5F) == RKAU_OK);
    }
    for (int frame = 0; frame < 6; ++frame) {
        context.update(0.01F);
        context.skip(game_frame);
    }
    CHECK(near(settled_level(context), 0.25));
}

TEST_CASE("a stream on a bus with the player volume 0 ducks no other bus") {
    MixContext context;
    context.host.streams.add("talk.wav", constant_wav(0.5, 480000));
    load(context, "[bus.sfx]\n[bus.voices]\n[bus.dialog]\nparent = 'voices'\n"
                  "[[ducking]]\nwhen = 'dialog'\ntarget = 'sfx'\namount_db = 20\n"
                  "attack_ms = 0\nrelease_ms = 0\n");
    REQUIRE(context.load_events("[events.talk]\nsounds = ['talk.wav']\nload = 'stream'\n"
                                "bus = 'dialog'\n",
                                "talk.toml") == RKAU_OK);
    REQUIRE(context.play("one") != 0);
    REQUIRE(context.play("talk") != 0);
    static_cast<void>(settled_level(context));
    CHECK(near(settled_level(context), gain_of(-20.0) + 0.5));
    REQUIRE(set_volume(context, "voices", 0.0F) == RKAU_OK);
    static_cast<void>(settled_level(context));
    CHECK(near(settled_level(context), 1.0));
    // Under -80 dB no one hears it, as for a sound that becomes virtual.
    REQUIRE(set_volume(context, "voices", 0.00005F) == RKAU_OK);
    static_cast<void>(settled_level(context));
    CHECK(near(settled_level(context), 1.0 + 0.000025));
    REQUIRE(set_volume(context, "voices", 1.0F) == RKAU_OK);
    static_cast<void>(settled_level(context));
    CHECK(near(settled_level(context), gain_of(-20.0) + 0.5));
}

TEST_CASE("the playback control does not allocate") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    const rkau_instance one = context.play("one");
    context.update();
    std::vector<float> samples(std::size_t{2} * game_frame);
    const std::size_t host_allocations = context.host.allocator.total_allocations();
    const std::size_t heap_allocations = rakit::test::global_new_calls();
    const rkau_bus_id sfx = context.bus("sfx");
    REQUIRE(rkau_bus_set_volume(context.get(), sfx, 0.5F) == RKAU_OK);
    pause(context, one);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    rkau_context_render(context.get(), samples.data(), game_frame);
    resume(context, one);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    rkau_context_render(context.get(), samples.data(), game_frame);
    REQUIRE(rkau_bus_stop_all(context.get(), sfx, 0.005F) == RKAU_OK);
    REQUIRE(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    rkau_context_render(context.get(), samples.data(), game_frame);
    CHECK(context.host.allocator.total_allocations() == host_allocations);
    CHECK(rakit::test::global_new_calls() == heap_allocations);
}

TEST_CASE("debug bus levels give the player volume of each bus") {
    MixContext context;
    CHECK(levels_of(context, 1).player_volume == 1.0F);
    REQUIRE(rkau_bus_set_volume(context.get(), 1, 0.75F) == RKAU_OK);
    // The value is the one that the game set last, also before the update.
    CHECK(levels_of(context, 1).player_volume == 0.75F);
    load(context, "[bus.sfx]\nvolume_db = -6\n");
    const rkau_bus_id sfx = context.bus("sfx");
    CHECK(levels_of(context, 1).player_volume == 0.75F);
    CHECK(levels_of(context, sfx).player_volume == 1.0F);
    REQUIRE(rkau_bus_set_volume(context.get(), sfx, 0.5F) == RKAU_OK);
    REQUIRE(change_file(context, "mix.toml", "[bus.other]\n") == RKAU_OK);
    CHECK(levels_of(context, sfx).player_volume == 0.5F);
    CHECK(levels_of(context, context.bus("other")).player_volume == 1.0F);
}

TEST_CASE("debug bus levels write only the fields of a host with the older struct") {
    const MixContext context;
    rkau_debug_bus_levels levels{};
    levels.struct_size = offsetof(rkau_debug_bus_levels, player_volume);
    levels.player_volume = 7.0F;
    CHECK(rkau_debug_get_bus_levels(context.get(), 1, &levels) == RKAU_OK);
    CHECK(levels.channel_count == 2);
    CHECK(levels.player_volume == 7.0F);
}

TEST_CASE("bus stop fades a tone out (golden)") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    REQUIRE(context.load_events("[events.tone]\nsounds = ['tone.wav']\nbus = 'sfx'\n",
                                "tone.toml") == RKAU_OK);
    REQUIRE(context.play("tone") != 0);
    context.update();
    WavAudio audio{.sample_rate = 48000, .channel_count = 2, .samples = context.render(3000)};
    REQUIRE(stop_all(context, "sfx", 0.05F) == RKAU_OK);
    context.update();
    const std::vector<float> samples = context.render(3000);
    audio.samples.insert(audio.samples.end(), samples.begin(), samples.end());
    CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "control_bus_stop", audio));
}

TEST_CASE("bus stop ends the sounds of the bus and the buses below it, and no other") {
    MixContext context;
    load(context, "[bus.sfx]\n[bus.steps]\nparent = 'sfx'\n[bus.dialog]\n");
    REQUIRE(context.load_events("[events.top]\nsounds = ['one.wav']\n", "top.toml") == RKAU_OK);
    const rkau_instance one = context.play("one");
    const rkau_instance deep = context.play("deep");
    const rkau_instance line = context.play("line");
    const rkau_instance top = context.play("top");
    context.update();
    context.skip(100);
    REQUIRE(stop_all(context, "sfx", 0.0F) == RKAU_OK);
    // The call itself changes the state, as rkau_instance_stop does.
    CHECK(state_of(context, one) == RKAU_INSTANCE_STATE_STOPPING);
    CHECK(state_of(context, deep) == RKAU_INSTANCE_STATE_STOPPING);
    CHECK(near(settled_level(context), 1.0));
    context.update();
    CHECK(has_ended(context, one));
    CHECK(has_ended(context, deep));
    CHECK(state_of(context, line) == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(state_of(context, top) == RKAU_INSTANCE_STATE_PLAYING);
    // The master bus has all sounds.
    REQUIRE(stop_all(context, "master", 0.0F) == RKAU_OK);
    CHECK(near(settled_level(context), 0.0));
    context.update();
    CHECK(has_ended(context, line));
    CHECK(has_ended(context, top));
}

TEST_CASE("bus stop of master works without a mix") {
    MixContext context;
    load(context, "");
    const rkau_instance one = context.play("one");
    context.update();
    REQUIRE(rkau_bus_stop_all(context.get(), 1, 0.0F) == RKAU_OK);
    CHECK(near(settled_level(context), 0.0));
    context.update();
    CHECK(has_ended(context, one));
}

TEST_CASE("bus stop with the event fade uses the fade_out of each event") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    REQUIRE(context.load_events("[events.slow]\nsounds = ['one.wav']\nbus = 'sfx'\nfade_out = 0.1\n"
                                "[events.fast]\nsounds = ['one.wav']\nbus = 'sfx'\n",
                                "fades.toml") == RKAU_OK);
    REQUIRE(context.play("slow") != 0);
    REQUIRE(context.play("fast") != 0);
    context.update();
    context.skip(100);
    REQUIRE(stop_all(context, "sfx", RKAU_FADE_EVENT) == RKAU_OK);
    context.update();
    const std::vector<float> samples = context.render_left(4900);
    // "fast" ends at once, and "slow" goes down over 4800 frames.
    CHECK(near(static_cast<double>(samples[2399]), 0.5));
    CHECK(near(static_cast<double>(samples[4799]), 0.0));
}

TEST_CASE("bus stop does not stop a sound that plays after it") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    const rkau_instance old = context.play("one");
    // This one did not start yet: it ends with no sound.
    REQUIRE(stop_all(context, "sfx", 1.0F) == RKAU_OK);
    const rkau_instance next = context.play("one");
    CHECK(near(settled_level(context), 1.0));
    CHECK(has_ended(context, old));
    CHECK(state_of(context, next) == RKAU_INSTANCE_STATE_PLAYING);
}

TEST_CASE("bus stop never makes a fade longer") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    const rkau_instance quick = context.play("one");
    const rkau_instance slow = context.play("one");
    context.update();
    context.skip(480);
    // One stop waits for the update, and the other one fades already.
    REQUIRE(rkau_instance_stop(context.get(), slow, 1.0F) == RKAU_OK);
    context.update();
    context.skip(4800);
    REQUIRE(rkau_instance_stop(context.get(), quick, 0.0F) == RKAU_OK);
    REQUIRE(stop_all(context, "sfx", 2.0F) == RKAU_OK);
    context.update(0.1F);
    const std::vector<float> samples = context.render_left(4800);
    // Only "slow" plays, and it goes on in its line of 1 s.
    CHECK(near(static_cast<double>(samples.front()), 1.0 - (4801.0 / 48000.0)));
    CHECK(near(static_cast<double>(samples.back()), 0.8));
    // A shorter one counts, from the volume of now.
    REQUIRE(stop_all(context, "sfx", 0.01F) == RKAU_OK);
    context.update(0.1F);
    const std::vector<float> end = context.render_left(480);
    CHECK(near(static_cast<double>(end[239]), 0.4));
    CHECK(near(static_cast<double>(end[479]), 0.0));
}

TEST_CASE("bus stop never makes a fade longer while the game time stands") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    const rkau_instance slow = context.play("one");
    context.update();
    context.skip(480);
    REQUIRE(rkau_instance_stop(context.get(), slow, 0.1F) == RKAU_OK);
    context.update(0.0F);
    context.skip(3840);
    // 20 ms of the fade are left.
    REQUIRE(stop_all(context, "sfx", 0.05F) == RKAU_OK);
    context.update(0.0F);
    const std::vector<float> samples = context.render_left(960);
    CHECK(near(static_cast<double>(samples.front()), 0.2 - (1.0 / 4800.0)));
    CHECK(near(static_cast<double>(samples.back()), 0.0));
}

TEST_CASE(
    "bus stop with a longer fade keeps the loudness of the running fade for the voice choice") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    const rkau_instance slow = context.play("one");
    context.update();
    context.skip(480);
    REQUIRE(rkau_instance_stop(context.get(), slow, 0.1F) == RKAU_OK);
    context.update();
    context.skip(3840);
    REQUIRE(stop_all(context, "sfx", 2.0F) == RKAU_OK);
    context.update(0.08F);
    context.skip(480);
    context.update(0.01F);
    rkau_debug_voice voice{};
    voice.struct_size = sizeof(voice);
    std::uint32_t count = 0;
    REQUIRE(rkau_debug_get_voices(context.get(), &voice, 1, &count) == RKAU_OK);
    REQUIRE(count == 1);
    CHECK(near(static_cast<double>(voice.loudness_db), -20.0));
}

TEST_CASE("bus stop makes the last stop of an instance shorter, but not longer, in one update") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    const rkau_instance one = context.play("one");
    const rkau_instance next = context.play("one");
    context.update();
    context.skip(480);
    // A new stop of the game counts, also when it is a longer one.
    REQUIRE(rkau_instance_stop(context.get(), one, 0.01F) == RKAU_OK);
    REQUIRE(stop_all(context, "sfx", 0.02F) == RKAU_OK);
    REQUIRE(rkau_instance_stop(context.get(), next, 0.1F) == RKAU_OK);
    context.update();
    const std::vector<float> samples = context.render_left(4800);
    CHECK(near(static_cast<double>(samples[239]), 0.5 + 0.95));
    CHECK(near(static_cast<double>(samples[479]), 0.9));
    CHECK(near(static_cast<double>(samples[2399]), 0.5));
}

TEST_CASE("bus stop ends the sounds of a paused bus at once, also a new one") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    const rkau_instance one = context.play("one");
    context.update();
    context.skip(100);
    pause_bus(context, context.bus("sfx"));
    context.update();
    context.skip(1000);
    const rkau_instance next = context.play("one");
    context.update();
    REQUIRE(stop_all(context, "sfx", 5.0F) == RKAU_OK);
    context.update();
    context.skip(100);
    context.update();
    CHECK(has_ended(context, one));
    CHECK(has_ended(context, next));
}

TEST_CASE("bus stop lets the echoes of the bus die away") {
    MixContext context;
    load(context, "[bus.room]\n[bus.room.reverb]\ndecay_seconds = 1\n"
                  "[bus.sfx]\n[bus.sfx.sends]\nroom = 0\n");
    REQUIRE(context.load_events("[events.tone]\nsounds = ['tone.wav']\nbus = 'sfx'\n",
                                "tone.toml") == RKAU_OK);
    const rkau_instance tone = context.play("tone");
    context.update();
    context.skip(9600);
    REQUIRE(stop_all(context, "sfx", 0.0F) == RKAU_OK);
    REQUIRE(stop_all(context, "room", 0.0F) == RKAU_OK);
    context.update();
    context.skip(480);
    context.update();
    CHECK(has_ended(context, tone));
    const std::vector<float> echo = context.render_left(4800);
    CHECK(std::ranges::max(echo) > 0.01F);
    context.skip(96000);
    CHECK(std::ranges::max(context.render_left(4800)) < 0.001F);
}

TEST_CASE("bus stop finds the sounds of a changed mix") {
    MixContext context;
    load(context, "[bus.sfx]\n[bus.steps]\n");
    const rkau_instance deep = context.play("deep");
    context.update();
    const rkau_bus_id sfx = context.bus("sfx");
    const rkau_bus_id steps = context.bus("steps");
    // steps moves below sfx, and sfx has another index.
    REQUIRE(change_file(context, "mix.toml",
                        "[bus.first]\n[bus.sfx]\n[bus.steps]\nparent = 'sfx'\n") == RKAU_OK);
    REQUIRE(rkau_bus_stop_all(context.get(), context.bus("first"), 0.0F) == RKAU_OK);
    CHECK(state_of(context, deep) == RKAU_INSTANCE_STATE_PLAYING);
    // A bus that is gone has no sounds: they play on master.
    REQUIRE(change_file(context, "mix.toml", "[bus.sfx]\n") == RKAU_OK);
    REQUIRE(rkau_bus_stop_all(context.get(), steps, 0.0F) == RKAU_OK);
    REQUIRE(rkau_bus_stop_all(context.get(), sfx, 0.0F) == RKAU_OK);
    CHECK(state_of(context, deep) == RKAU_INSTANCE_STATE_PLAYING);
    REQUIRE(change_file(context, "mix.toml", "[bus.sfx]\n[bus.steps]\nparent = 'sfx'\n") ==
            RKAU_OK);
    REQUIRE(rkau_bus_stop_all(context.get(), sfx, 0.0F) == RKAU_OK);
    CHECK(state_of(context, deep) == RKAU_INSTANCE_STATE_STOPPING);
}

TEST_CASE("bus stop rejects bad arguments and stops nothing") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    const rkau_instance one = context.play("one");
    const rkau_bus_id sfx = context.bus("sfx");
    constexpr float nan = std::numeric_limits<float>::quiet_NaN();
    constexpr float infinity = std::numeric_limits<float>::infinity();
    for (const float fade : {-0.5F, -2.0F, nan, infinity, -infinity}) {
        CHECK(rkau_bus_stop_all(context.get(), sfx, fade) == RKAU_ERROR_INVALID_ARGUMENT);
    }
    for (const rkau_bus_id bus : {rkau_bus_id{0}, rkau_bus_id{3}, UINT32_MAX}) {
        CHECK(rkau_bus_stop_all(context.get(), bus, 0.0F) == RKAU_ERROR_INVALID_ARGUMENT);
    }
    CHECK(rkau_bus_stop_all(nullptr, sfx, 0.0F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(state_of(context, one) == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(near(settled_level(context), 1.0));
}

TEST_CASE("stops, instance pause, loop end and music from a stream callback give an error") {
    // The host calls the library while it opens a stream, in the update.
    struct StoppingStreams {
        rkau_stream_interface inner{};
        rkau_context* context = nullptr;
        rkau_instance instance = 0;
        rkau_result stopped = RKAU_OK;
        rkau_result paused = RKAU_OK;
        rkau_result loop_ended = RKAU_OK;
        rkau_result music_played = RKAU_OK;
        rkau_result music_stopped = RKAU_OK;
        rkau_result music_param_set = RKAU_OK;
        rkau_result volume_set = RKAU_ERROR_INVALID_ARGUMENT;

        static rkau_result open(void* user_data, const char* path, std::size_t path_length,
                                void** out_stream, std::uint64_t* out_size) noexcept {
            auto& self = *static_cast<StoppingStreams*>(user_data);
            if (self.context != nullptr) {
                self.stopped = rkau_bus_stop_all(self.context, 1, 0.0F);
                self.paused = rkau_instance_set_paused(self.context, self.instance, 1);
                self.loop_ended = rkau_instance_end_loop(self.context, self.instance);
                self.music_played = rkau_music_play(self.context, 1, 0);
                self.music_stopped = rkau_music_stop(self.context, 0.0F);
                self.music_param_set = rkau_music_set_param(self.context, 1, 1, 0.5F);
                self.volume_set = rkau_bus_set_volume(self.context, 1, 0.5F);
            }
            return self.inner.open(self.inner.user_data, path, path_length, out_stream, out_size);
        }
        static rkau_result read(void* user_data, void* stream, std::uint64_t offset, void* buffer,
                                std::size_t size, rkau_stream_request* request) noexcept {
            const auto& self = *static_cast<const StoppingStreams*>(user_data);
            return self.inner.read(self.inner.user_data, stream, offset, buffer, size, request);
        }
        static void close(void* user_data, void* stream) noexcept {
            const auto& self = *static_cast<const StoppingStreams*>(user_data);
            self.inner.close(self.inner.user_data, stream);
        }
    };
    TestHost host;
    host.files.add("events.toml", "[events.talk]\nsounds = ['talk.wav']\nload = 'stream'\n"
                                  "[music.fight]\nbpm = 120\nparams.danger = { range = [0, 1] "
                                  "}\n[music.fight.sections.calm]\n"
                                  "bars = 1\nlayers = [{ sound = 'talk.wav' }]\n");
    host.streams.add("talk.wav", constant_wav(0.5, 48000));
    StoppingStreams streams{.inner = host.streams.interface()};
    rkau_context_desc desc = host.context_desc();
    desc.streams = rkau_stream_interface{
        .user_data = &streams,
        .open = &StoppingStreams::open,
        .read = &StoppingStreams::read,
        .close = &StoppingStreams::close,
    };
    const rakit::test::TestContext context(desc);
    constexpr std::string_view path = "events.toml";
    REQUIRE(rkau_event_file_load(context.get(), path.data(), path.size()) == RKAU_OK);
    rkau_event_id talk = 0;
    REQUIRE(rkau_event_find(context.get(), "talk", 4, &talk) == RKAU_OK);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), talk, &instance) == RKAU_OK);
    streams.context = context.get();
    streams.instance = instance;
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    CHECK(streams.stopped == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(streams.paused == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(streams.loop_ended == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(streams.music_played == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(streams.music_stopped == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(streams.music_param_set == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(streams.volume_set == RKAU_OK);
    streams.context = nullptr;
    rkau_instance_state state = RKAU_INSTANCE_STATE_ENDED;
    CHECK(rkau_instance_get_state(context.get(), instance, &state) == RKAU_OK);
    CHECK(state == RKAU_INSTANCE_STATE_PLAYING);
}

TEST_CASE("instance pause and resume of a tone (golden)") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    REQUIRE(context.load_events("[events.tone]\nsounds = ['tone.wav']\nbus = 'sfx'\n",
                                "tone.toml") == RKAU_OK);
    const rkau_instance tone = context.play("tone");
    WavAudio audio{.sample_rate = 48000, .channel_count = 2, .samples = {}};
    const auto add = [&](std::size_t frames) {
        context.update();
        const std::vector<float> samples = context.render(frames);
        audio.samples.insert(audio.samples.end(), samples.begin(), samples.end());
    };
    add(3000);
    pause(context, tone);
    add(2000);
    resume(context, tone);
    add(3000);
    CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "control_instance_pause", audio));
}

TEST_CASE("instance pause keeps the position of one sound while the bus plays on") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    const rkau_instance ramp = context.play("ramp");
    const rkau_instance one = context.play("one");
    context.update();
    context.skip(1000);
    pause(context, ramp);
    // From the next update.
    CHECK(near(static_cast<double>(context.render_left(100).back()),
               1.0 + static_cast<double>(ramp_at(1099))));
    context.update();
    context.skip(bus_ramp_frames);
    CHECK(context.render_left(1000) == std::vector<float>(1000, 1.0F));
    context.update();
    // It gives its voice away, as on a paused bus.
    CHECK(state_of(context, ramp) == RKAU_INSTANCE_STATE_VIRTUAL);
    CHECK(state_of(context, one) == RKAU_INSTANCE_STATE_PLAYING);
    context.skip(5000);
    // A second pause changes nothing.
    pause(context, ramp);
    context.update();
    context.skip(100);
    resume(context, ramp);
    REQUIRE(rkau_instance_stop(context.get(), one, 0.0F) == RKAU_OK);
    context.update();
    CHECK(state_of(context, ramp) == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(count_differences(context.render_left(1000), resumed_ramp(1100 + bus_ramp_frames, 1000),
                            1e-6F) == 0);
}

TEST_CASE("instance pause before the start waits at the first frame, and starts with no ramp") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    const rkau_instance ramp = context.play("ramp");
    pause(context, ramp);
    CHECK(state_of(context, ramp) == RKAU_INSTANCE_STATE_VIRTUAL);
    context.update();
    CHECK(is_silent(context.render_left(1000)));
    context.update();
    CHECK(state_of(context, ramp) == RKAU_INSTANCE_STATE_VIRTUAL);
    resume(context, ramp);
    context.update();
    const std::vector<float> samples = context.render_left(1000);
    CHECK(samples.front() == ramp_at(0));
    CHECK(samples.back() == ramp_at(999));
}

TEST_CASE("instance pause between the start and the first render waits at the first frame") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    const rkau_instance ramp = context.play("ramp");
    context.update();
    pause(context, ramp);
    context.update();
    CHECK(is_silent(context.render_left(1000)));
    resume(context, ramp);
    context.update();
    CHECK(context.render_left(1).front() == ramp_at(0));
}

TEST_CASE("instance pause and resume in one update changes nothing") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    const rkau_instance ramp = context.play("ramp");
    context.update();
    context.skip(100);
    pause(context, ramp);
    resume(context, ramp);
    context.update();
    const std::vector<float> samples = context.render_left(500);
    CHECK(samples.front() == ramp_at(100));
    CHECK(samples.back() == ramp_at(599));
}

TEST_CASE("instance resume during the ramp out goes up again from the volume of now") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    const rkau_instance one = context.play("one");
    context.update();
    context.skip(1000);
    pause(context, one);
    context.update();
    context.skip(120);
    resume(context, one);
    context.update();
    const std::vector<float> samples = context.render_left(200);
    for (std::size_t frame = 0; frame < samples.size(); ++frame) {
        CHECK(near(static_cast<double>(samples[frame]),
                   std::min(static_cast<double>(120 + frame + 1) / 240.0, 1.0)));
    }
}

TEST_CASE("instance pause and bus pause: the sound plays only when both are off") {
    for (const bool bus_first : {false, true}) {
        MixContext context;
        load(context, "[bus.sfx]\n");
        const rkau_bus_id sfx = context.bus("sfx");
        const rkau_instance ramp = context.play("ramp");
        context.update();
        context.skip(1000);
        // Both pauses in one update: one ramp out.
        pause(context, ramp);
        pause_bus(context, sfx);
        context.update();
        context.skip(1000);
        if (bus_first) {
            resume_bus(context, sfx);
        } else {
            resume(context, ramp);
        }
        context.update();
        CHECK(is_silent(context.render_left(1000)));
        if (bus_first) {
            resume(context, ramp);
        } else {
            resume_bus(context, sfx);
        }
        context.update();
        CHECK(count_differences(context.render_left(1000),
                                resumed_ramp(1000 + bus_ramp_frames, 1000), 1e-6F) == 0);
    }
}

TEST_CASE("instance pause during the ramp out of its bus loses no frame when the bus resumes") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    const rkau_bus_id sfx = context.bus("sfx");
    const rkau_instance ramp = context.play("ramp");
    context.update();
    context.skip(1000);
    pause_bus(context, sfx);
    context.update();
    context.skip(128);
    pause(context, ramp);
    context.update();
    context.skip(128);
    resume_bus(context, sfx);
    context.update();
    CHECK(is_silent(context.render_left(1000)));
    resume(context, ramp);
    context.update();
    CHECK(count_differences(context.render_left(1000), resumed_ramp(1000 + bus_ramp_frames, 1000),
                            1e-6F) == 0);
}

TEST_CASE("a paused instance stays silent when its pause changes places with the one of the bus") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    const rkau_bus_id sfx = context.bus("sfx");
    const rkau_instance ramp = context.play("ramp");
    context.update();
    context.skip(1000);
    pause_bus(context, sfx);
    context.update();
    context.skip(1000);
    // In one update, the bus plays again and the instance pauses, and then
    // the other way round.
    resume_bus(context, sfx);
    pause(context, ramp);
    context.update();
    CHECK(is_silent(context.render_left(1000)));
    pause_bus(context, sfx);
    resume(context, ramp);
    context.update();
    CHECK(is_silent(context.render_left(1000)));
    resume_bus(context, sfx);
    context.update();
    CHECK(count_differences(context.render_left(1000), resumed_ramp(1000 + bus_ramp_frames, 1000),
                            1e-6F) == 0);
}

TEST_CASE("a stop ends a paused instance at once, also with a resume in the same update") {
    for (const bool resumed : {false, true}) {
        MixContext context;
        load(context, "[bus.sfx]\n");
        const rkau_instance one = context.play("one");
        const rkau_instance next = context.play("one");
        pause(context, next);
        context.update();
        context.skip(100);
        pause(context, one);
        context.update();
        context.skip(1000);
        for (const rkau_instance instance : {one, next}) {
            REQUIRE(rkau_instance_stop(context.get(), instance, 5.0F) == RKAU_OK);
            if (resumed) {
                resume(context, instance);
            }
        }
        context.update();
        CHECK(is_silent(context.render_left(1000)));
        context.update();
        CHECK(has_ended(context, one));
        CHECK(has_ended(context, next));
    }
}

TEST_CASE("a stop ends a paused stream at once, also with a resume in the same update") {
    MixContext context;
    context.host.streams.add("talk.wav", constant_wav(0.5, 480000));
    load(context, "[bus.sfx]\n");
    REQUIRE(context.load_events("[events.talk]\nsounds = ['talk.wav']\nload = 'stream'\n"
                                "bus = 'sfx'\n",
                                "talk.toml") == RKAU_OK);
    const rkau_instance talk = context.play("talk");
    static_cast<void>(settled_level(context));
    CHECK(near(settled_level(context), 0.5));
    pause(context, talk);
    CHECK(near(settled_level(context), 0.0));
    REQUIRE(rkau_instance_stop(context.get(), talk, 5.0F) == RKAU_OK);
    resume(context, talk);
    context.update();
    CHECK(is_silent(context.render_left(1000)));
}

TEST_CASE("a pause ends an instance that fades out after a stop") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    const rkau_instance one = context.play("one");
    context.update();
    context.skip(100);
    REQUIRE(rkau_instance_stop(context.get(), one, 5.0F) == RKAU_OK);
    context.update();
    context.skip(100);
    pause(context, one);
    context.update();
    context.skip(bus_ramp_frames);
    CHECK(is_silent(context.render_left(100)));
    context.update();
    CHECK(has_ended(context, one));
}

TEST_CASE("a paused instance counts for max_instances and ducks no bus") {
    MixContext context;
    load(context, "[bus.sfx]\n[bus.dialog]\n"
                  "[[ducking]]\nwhen = 'dialog'\ntarget = 'sfx'\namount_db = 20\n"
                  "attack_ms = 0\nrelease_ms = 0\n");
    REQUIRE(context.load_events("[events.single]\nsounds = ['zero.wav']\nbus = 'dialog'\n"
                                "max_instances = 1\nat_limit = 'skip'\n",
                                "single.toml") == RKAU_OK);
    REQUIRE(context.play("one") != 0);
    const rkau_instance single = context.play("single");
    static_cast<void>(settled_level(context));
    CHECK(near(settled_level(context), 0.1));
    pause(context, single);
    static_cast<void>(settled_level(context));
    CHECK(near(settled_level(context), 1.0));
    CHECK(context.play("single") == 0);
    resume(context, single);
    static_cast<void>(settled_level(context));
    CHECK(near(settled_level(context), 0.1));
}

TEST_CASE("instance pause of a stream keeps its frames and counts no underrun") {
    MixContext context;
    std::vector<double> samples(480000);
    for (std::size_t frame = 0; frame < samples.size(); ++frame) {
        samples[frame] = static_cast<double>(ramp_at(frame)) * 0.1;
    }
    context.host.streams.add(
        "long.wav",
        rakit::test::make_wav(rakit::test::WavSpec{.encoding = rakit::test::WavEncoding::float32},
                              samples));
    load(context, "[bus.sfx]\n");
    REQUIRE(context.load_events("[events.long]\nsounds = ['long.wav']\nload = 'stream'\n"
                                "bus = 'sfx'\n",
                                "long.toml") == RKAU_OK);
    const rkau_instance stream = context.play("long");
    // It waits at its first frame, and starts as it is.
    pause(context, stream);
    for (int frame = 0; frame < 4; ++frame) {
        context.update(0.01F);
        CHECK(is_silent(context.render_left(game_frame)));
    }
    resume(context, stream);
    context.update();
    std::vector<float> expected = resumed_ramp(0, 480);
    const std::vector<float> start = context.render_left(480);
    CHECK(near(static_cast<double>(start[0]), static_cast<double>(ramp_at(0)) * 0.1));
    CHECK(near(static_cast<double>(start[100]), static_cast<double>(ramp_at(100)) * 0.1));
    pause(context, stream);
    context.update();
    context.skip(96000);
    context.update();
    CHECK(is_silent(context.render_left(480)));
    resume(context, stream);
    context.update();
    expected = resumed_ramp(480 + bus_ramp_frames, 960);
    std::vector<float> resumed = context.render_left(960);
    for (float& sample : resumed) {
        sample *= 10.0F;
    }
    CHECK(count_differences(resumed, expected, 1e-5F) == 0);
    rkau_debug_counters counters{};
    counters.struct_size = sizeof(counters);
    REQUIRE(rkau_debug_get_counters(context.get(), &counters) == RKAU_OK);
    CHECK(counters.stream_underruns == 0);
}

TEST_CASE("instance pause keeps the position of a virtual instance") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    const rkau_instance ramp = context.play("ramp");
    context.update();
    context.skip(1000);
    // The bus is silent, so the instance is virtual and moves on.
    REQUIRE(set_volume(context, "sfx", 0.0F) == RKAU_OK);
    context.update();
    context.skip(2000);
    pause(context, ramp);
    context.update();
    context.skip(5000);
    REQUIRE(set_volume(context, "sfx", 1.0F) == RKAU_OK);
    context.update();
    context.skip(5000);
    resume(context, ramp);
    context.update();
    CHECK(count_differences(context.render_left(1000), resumed_ramp(3000 + bus_ramp_frames, 1000),
                            1e-6F) == 0);
}

TEST_CASE("instance pause stays over a mix reload") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    const rkau_instance ramp = context.play("ramp");
    context.update();
    context.skip(1000);
    pause(context, ramp);
    context.update();
    context.skip(1000);
    REQUIRE(change_file(context, "mix.toml", "[bus.first]\n[bus.sfx]\n") == RKAU_OK);
    context.update();
    CHECK(is_silent(context.render_left(1000)));
    resume(context, ramp);
    context.update();
    CHECK(count_differences(context.render_left(1000), resumed_ramp(1000 + bus_ramp_frames, 1000),
                            1e-6F) == 0);
}

TEST_CASE("instance pauses that find a full command queue go at a later update") {
    MixContext context(2, 2);
    load(context, "[bus.sfx]\n");
    std::vector<rkau_instance> instances;
    instances.reserve(5);
    for (int count = 0; count < 5; ++count) {
        instances.push_back(context.play("one"));
    }
    const auto run = [&] {
        for (int frame = 0; frame < 12; ++frame) {
            context.update(0.01F);
            context.skip(game_frame);
        }
    };
    run();
    CHECK(near(settled_level(context), 5.0));
    for (const rkau_instance instance : instances) {
        pause(context, instance);
    }
    run();
    CHECK(near(settled_level(context), 0.0));
    for (const rkau_instance instance : instances) {
        resume(context, instance);
    }
    run();
    CHECK(near(settled_level(context), 5.0));
}

TEST_CASE("instance pause that finds a full command queue loses no frame of the sound") {
    // The sound that tells its position is at each place of the queue once.
    for (int place = 0; place < 5; ++place) {
        MixContext context(2, 2);
        load(context, "[bus.sfx]\n[bus.dialog]\n");
        std::vector<rkau_instance> instances;
        instances.reserve(5);
        for (int count = 0; count < 5; ++count) {
            instances.push_back(context.play(count == place ? "ramp" : "line"));
        }
        std::vector<float> played;
        const auto run = [&] {
            for (int frame = 0; frame < 12; ++frame) {
                context.update(0.001F);
                const std::vector<float> samples = context.render_left(480);
                played.insert(played.end(), samples.begin(), samples.end());
            }
        };
        run();
        std::ranges::for_each(instances, [&](rkau_instance sound) { pause(context, sound); });
        run();
        CHECK(played.back() == 0.0F);
        // Each frame that played has a value above 0.
        const auto position = static_cast<std::size_t>(
            std::ranges::count_if(played, [](float sample) { return sample > 0.0F; }));
        played.clear();
        std::ranges::for_each(instances, [&](rkau_instance sound) { resume(context, sound); });
        run();
        const auto first = std::ranges::find_if(played, [](float sample) { return sample > 0.0F; });
        REQUIRE(played.end() - first >= 1000);
        CHECK(count_differences(std::vector<float>(first, first + 1000),
                                resumed_ramp(position, 1000), 1e-6F) == 0);
    }
}

TEST_CASE("instance pause rejects bad arguments and changes nothing") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    const rkau_instance one = context.play("one");
    const rkau_instance ended = context.play("one");
    REQUIRE(rkau_instance_stop(context.get(), ended, 0.0F) == RKAU_OK);
    context.update();
    context.update();
    CHECK(set_paused(context, ended, 1) == RKAU_ERROR_STALE_HANDLE);
    CHECK(set_paused(context, 0, 1) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(set_paused(context, one + 7, 1) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(set_paused(context, one, 2) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_instance_set_paused(nullptr, one, 1) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(near(settled_level(context), 1.0));
    // The slot of an ended instance keeps no pause for the next one.
    const rkau_instance paused = context.play("one");
    pause(context, paused);
    REQUIRE(rkau_instance_stop(context.get(), paused, 0.0F) == RKAU_OK);
    context.update();
    context.update();
    REQUIRE(context.play("one") != 0);
    CHECK(near(settled_level(context), 2.0));
}
