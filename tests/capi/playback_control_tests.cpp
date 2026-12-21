// Tests of the playback control through the C API: the player volume of a
// bus.
#include "global_new_counter.hpp"
#include "golden_wav.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_test.hpp"
#include "reload_support.hpp"
#include "wav_bytes.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::change_file;
using rakit::test::constant_wav;
using rakit::test::count_differences;
using rakit::test::gain_of;
using rakit::test::game_frame;
using rakit::test::matches_golden_wav;
using rakit::test::MixContext;
using rakit::test::near;
using rakit::test::ramp_at;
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

TEST_CASE("player volume of a bus that a reload removes is back with the bus") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    const rkau_bus_id sfx = context.bus("sfx");
    REQUIRE(set_volume(context, "sfx", 0.25F) == RKAU_OK);
    context.update();
    REQUIRE(change_file(context, "mix.toml", "[bus.other]\n") == RKAU_OK);
    REQUIRE(context.play("one") != 0);
    CHECK(near(settled_level(context), 1.0));
    // A change while the bus is away counts too.
    REQUIRE(rkau_bus_set_volume(context.get(), sfx, 0.5F) == RKAU_OK);
    CHECK(near(settled_level(context), 1.0));
    REQUIRE(change_file(context, "mix.toml", "[bus.other]\n[bus.sfx]\n") == RKAU_OK);
    CHECK(near(settled_level(context), 0.5));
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

TEST_CASE("a muted stream ducks no other bus") {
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
    REQUIRE(set_volume(context, "voices", 1.0F) == RKAU_OK);
    static_cast<void>(settled_level(context));
    CHECK(near(settled_level(context), gain_of(-20.0) + 0.5));
}

TEST_CASE("an update and a render with a new player volume do not allocate") {
    MixContext context;
    load(context, "[bus.sfx]\n");
    REQUIRE(context.play("one") != 0);
    context.update();
    std::vector<float> samples(std::size_t{2} * game_frame);
    const std::size_t host_allocations = context.host.allocator.total_allocations();
    const std::size_t heap_allocations = rakit::test::global_new_calls();
    const rkau_bus_id sfx = context.bus("sfx");
    REQUIRE(rkau_bus_set_volume(context.get(), sfx, 0.5F) == RKAU_OK);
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
