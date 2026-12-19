// Tests of the debug tools of rakit_audio_debug.h: memory, pools, counters,
// the voice list, bus levels and render times.
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_test.hpp"
#include "scene.hpp"
#include "test_host.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::Limits;
using rakit::test::MixContext;
using rakit::test::Scene;

namespace {

// The memory values of `tag` from the debug tools.
rkau_debug_memory memory_of(const rkau_context* context, rkau_memory_tag tag) {
    rkau_debug_memory memory{};
    memory.struct_size = sizeof(memory);
    CHECK(rkau_debug_get_memory(context, tag, &memory) == RKAU_OK);
    return memory;
}

constexpr std::string_view one_event = R"toml(
[events.tone]
sounds = ["tone.wav"]
bus = "music"
)toml";

constexpr std::string_view one_bus = R"toml(
[bus.music]
volume_db = -6
)toml";

} // namespace

TEST_CASE("debug memory of each tag is equal to the counts of the host allocator") {
    MixContext mix;
    REQUIRE(mix.get() != nullptr);
    REQUIRE(mix.load_mix(one_bus) == RKAU_OK);
    REQUIRE(mix.load_events(one_event) == RKAU_OK);
    static_cast<void>(mix.play("tone"));
    mix.update();
    mix.skip(512);
    for (rkau_memory_tag tag = RKAU_MEMORY_TAG_CONTEXT; tag <= RKAU_MEMORY_TAG_PLUGIN; ++tag) {
        const rkau_debug_memory memory = memory_of(mix.get(), tag);
        CHECK(memory.current_bytes == mix.host.allocator.live_bytes(tag));
        CHECK(memory.peak_bytes == mix.host.allocator.peak_bytes(tag));
    }
    // The load of a file uses temporary memory and gives it back.
    CHECK(memory_of(mix.get(), RKAU_MEMORY_TAG_TEMPORARY).current_bytes == 0);
    CHECK(memory_of(mix.get(), RKAU_MEMORY_TAG_TEMPORARY).peak_bytes > 0);
    CHECK(memory_of(mix.get(), RKAU_MEMORY_TAG_SOUND).current_bytes > 0);
}

namespace {

// The use of `pool` from the debug tools.
rkau_debug_pool_use pool_of(const rkau_context* context, rkau_debug_pool pool) {
    rkau_debug_pool_use use{};
    use.struct_size = sizeof(use);
    CHECK(rkau_debug_get_pool(context, pool, &use) == RKAU_OK);
    return use;
}

constexpr std::string_view loops = R"toml(
[events.one]
sounds = ["one.wav"]
loop = true
[events.ogg]
sounds = ["loop.ogg"]
loop = true
[events.stream]
sounds = ["stream.wav"]
load = "stream"
loop = true
)toml";

} // namespace

TEST_CASE("debug pools: instances and voices in use, with their peak") {
    Scene scene(Limits{.voices = 2, .instances = 8}, loops);
    REQUIRE(scene.ok());
    const rkau_instance first = scene.play("one");
    const rkau_instance second = scene.play("one");
    const rkau_instance third = scene.play("one");
    scene.run(512);
    rkau_debug_pool_use instances = pool_of(scene.get(), RKAU_DEBUG_POOL_INSTANCES);
    CHECK(instances.size == 8);
    CHECK(instances.used == 3);
    CHECK(instances.peak_used == 3);
    CHECK(instances.bytes > 0);
    rkau_debug_pool_use voices = pool_of(scene.get(), RKAU_DEBUG_POOL_VOICES);
    CHECK(voices.size == 2);
    CHECK(voices.used == 2);
    CHECK(voices.peak_used == 2);
    scene.stop(first);
    scene.stop(second);
    scene.stop(third);
    scene.run(2048);
    instances = pool_of(scene.get(), RKAU_DEBUG_POOL_INSTANCES);
    CHECK(instances.used == 0);
    CHECK(instances.peak_used == 3);
    voices = pool_of(scene.get(), RKAU_DEBUG_POOL_VOICES);
    CHECK(voices.used == 0);
    CHECK(voices.peak_used == 2);
}

TEST_CASE("debug pools: commands that wait in a full queue") {
    Scene scene(Limits{.voices = 16, .instances = 16, .commands = 4}, loops);
    REQUIRE(scene.ok());
    for (int play = 0; play < 10; ++play) {
        scene.play("one");
    }
    // No render takes the commands, so the queue stays full.
    scene.update();
    const rkau_debug_pool_use commands = pool_of(scene.get(), RKAU_DEBUG_POOL_COMMANDS);
    CHECK(commands.size == 4);
    CHECK(commands.used == 4);
    CHECK(commands.peak_used == 4);
    CHECK(commands.bytes > 0);
    scene.run(4096);
    CHECK(pool_of(scene.get(), RKAU_DEBUG_POOL_COMMANDS).used < 4);
    CHECK(pool_of(scene.get(), RKAU_DEBUG_POOL_COMMANDS).peak_used == 4);
}

TEST_CASE("debug pools: decoders and streams in use") {
    Scene scene(Limits{.voices = 8, .instances = 8, .decoders = 2, .streams = 3}, loops);
    REQUIRE(scene.ok());
    const rkau_instance stream = scene.play("stream");
    scene.play("ogg");
    scene.play("ogg");
    scene.play("ogg");
    scene.run(2048);
    const rkau_debug_pool_use decoders = pool_of(scene.get(), RKAU_DEBUG_POOL_DECODERS);
    CHECK(decoders.size == 2);
    CHECK(decoders.used == 2);
    CHECK(decoders.bytes > 0);
    rkau_debug_pool_use streams = pool_of(scene.get(), RKAU_DEBUG_POOL_STREAMS);
    CHECK(streams.size == 3);
    CHECK(streams.used == 1);
    CHECK(streams.bytes > 0);
    scene.stop(stream);
    scene.run(2048);
    streams = pool_of(scene.get(), RKAU_DEBUG_POOL_STREAMS);
    CHECK(streams.used == 0);
    CHECK(streams.peak_used == 1);
}

namespace {

// The bytes of each pool of a scene with `limits`.
std::vector<std::uint64_t> pool_bytes(const Limits& limits) {
    const Scene scene(limits, loops);
    CHECK(scene.ok());
    std::vector<std::uint64_t> bytes;
    for (rkau_debug_pool pool = RKAU_DEBUG_POOL_INSTANCES; pool <= RKAU_DEBUG_POOL_MARKERS;
         ++pool) {
        bytes.push_back(pool_of(scene.get(), pool).bytes);
    }
    bytes.push_back(memory_of(scene.get(), RKAU_MEMORY_TAG_POOL).current_bytes +
                    memory_of(scene.get(), RKAU_MEMORY_TAG_STREAM).current_bytes);
    return bytes;
}

// Checks that a larger limit makes only the pools in `grown` larger, by the
// memory that the context takes in addition.
void check_pools_grow(const Limits& small, const Limits& large,
                      std::initializer_list<rkau_debug_pool> grown) {
    const std::vector<std::uint64_t> before = pool_bytes(small);
    const std::vector<std::uint64_t> after = pool_bytes(large);
    const std::size_t memory = before.size() - 1;
    std::uint64_t growth = 0;
    for (std::size_t pool = 0; pool < memory; ++pool) {
        if (std::ranges::find(grown, pool) != grown.end()) {
            CHECK(after[pool] > before[pool]);
            growth += after[pool] - before[pool];
        } else {
            CHECK(after[pool] == before[pool]);
        }
    }
    CHECK(growth == after[memory] - before[memory]);
}

} // namespace

TEST_CASE("debug pools: the bytes of each pool are its own memory") {
    // Each instance has a voice, real or virtual.
    check_pools_grow(Limits{.instances = 8}, Limits{.instances = 16},
                     {RKAU_DEBUG_POOL_INSTANCES, RKAU_DEBUG_POOL_VOICES});
    check_pools_grow(Limits{.instances = 8, .commands = 16}, Limits{.instances = 8, .commands = 32},
                     {RKAU_DEBUG_POOL_COMMANDS});
    check_pools_grow(Limits{.instances = 8, .decoders = 2}, Limits{.instances = 8, .decoders = 3},
                     {RKAU_DEBUG_POOL_DECODERS});
    check_pools_grow(Limits{.instances = 8, .streams = 2}, Limits{.instances = 8, .streams = 3},
                     {RKAU_DEBUG_POOL_STREAMS});
}

TEST_CASE("debug pools: a stream that stops before its start frees its stream") {
    Scene scene(Limits{.voices = 8, .instances = 8, .streams = 3}, loops);
    REQUIRE(scene.ok());
    const rkau_instance stream = scene.play("stream");
    scene.stop(stream);
    scene.run(2048);
    CHECK(pool_of(scene.get(), RKAU_DEBUG_POOL_STREAMS).used == 0);
}

TEST_CASE("debug pools: the bytes of all pools are the pool and stream memory") {
    Scene scene(Limits{.voices = 8, .instances = 8, .streams = 3}, loops);
    REQUIRE(scene.ok());
    std::uint64_t bytes = 0;
    for (rkau_debug_pool pool = RKAU_DEBUG_POOL_INSTANCES; pool <= RKAU_DEBUG_POOL_MARKERS;
         ++pool) {
        bytes += pool_of(scene.get(), pool).bytes;
    }
    CHECK(bytes == memory_of(scene.get(), RKAU_MEMORY_TAG_POOL).current_bytes +
                       memory_of(scene.get(), RKAU_MEMORY_TAG_STREAM).current_bytes);
}

TEST_CASE("debug pools: the bytes of a pool grow with its size") {
    Scene small(Limits{.instances = 8}, loops);
    Scene large(Limits{.instances = 16}, loops);
    REQUIRE(small.ok());
    REQUIRE(large.ok());
    CHECK(pool_of(large.get(), RKAU_DEBUG_POOL_INSTANCES).bytes ==
          2 * pool_of(small.get(), RKAU_DEBUG_POOL_INSTANCES).bytes);
}

TEST_CASE("debug calls reject a null context, a null output, a bad struct size or value") {
    Scene scene(Limits(), loops);
    REQUIRE(scene.ok());
    rkau_debug_pool_use use{};
    use.struct_size = sizeof(use);
    use.size = 7;
    CHECK(rkau_debug_get_pool(nullptr, RKAU_DEBUG_POOL_INSTANCES, &use) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(use.size == 0);
    CHECK(rkau_debug_get_pool(scene.get(), RKAU_DEBUG_POOL_MARKERS + 1, &use) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_debug_get_pool(scene.get(), RKAU_DEBUG_POOL_INSTANCES, nullptr) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    use.struct_size = sizeof(use) + 1;
    use.size = 7;
    CHECK(rkau_debug_get_pool(scene.get(), RKAU_DEBUG_POOL_INSTANCES, &use) ==
          RKAU_ERROR_INVALID_STRUCT_SIZE);
    // A bad struct size zeroes the fields that the library knows.
    CHECK(use.struct_size == sizeof(use) + 1);
    CHECK(use.size == 0);
    rkau_debug_memory memory{};
    memory.struct_size = sizeof(memory);
    memory.peak_bytes = 7;
    CHECK(rkau_debug_get_memory(scene.get(), RKAU_MEMORY_TAG_PLUGIN + 1, &memory) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(memory.peak_bytes == 0);
    CHECK(rkau_debug_get_memory(nullptr, RKAU_MEMORY_TAG_SOUND, &memory) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    memory.struct_size = sizeof(memory) - 1;
    memory.current_bytes = 7;
    CHECK(rkau_debug_get_memory(scene.get(), RKAU_MEMORY_TAG_SOUND, &memory) ==
          RKAU_ERROR_INVALID_STRUCT_SIZE);
    CHECK(memory.current_bytes == 0);
    rkau_debug_counters counters{};
    counters.struct_size = sizeof(counters);
    CHECK(rkau_debug_get_counters(nullptr, &counters) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_debug_get_counters(scene.get(), nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    counters.struct_size = 4;
    CHECK(rkau_debug_get_counters(scene.get(), &counters) == RKAU_ERROR_INVALID_STRUCT_SIZE);
}

namespace {

// A clock that moves on by the next value of `steps` at each call, in
// nanoseconds: a render call then takes the step of its second clock call.
struct StepClock {
    std::vector<std::uint64_t> steps;
    std::size_t next = 0;
    std::uint64_t time = 0;
    std::size_t calls = 0;

    static std::uint64_t now(void* user_data) {
        auto* clock = static_cast<StepClock*>(user_data);
        clock->time += clock->steps[clock->next % clock->steps.size()];
        ++clock->next;
        ++clock->calls;
        return clock->time;
    }

    [[nodiscard]] rkau_debug_desc desc(rkau_debug_flags flags) {
        rkau_debug_desc desc{};
        desc.struct_size = sizeof(desc);
        desc.flags = flags;
        desc.clock = rkau_debug_clock{.user_data = this, .now = &StepClock::now};
        return desc;
    }
};

rkau_debug_render_times render_times_of(const rkau_context* context) {
    rkau_debug_render_times times{};
    times.struct_size = sizeof(times);
    CHECK(rkau_debug_get_render_times(context, &times) == RKAU_OK);
    return times;
}

} // namespace

TEST_CASE("debug render times: last call, and average and max of a 100 ms window") {
    MixContext mix;
    REQUIRE(mix.get() != nullptr);
    // Each render call starts 1 ms after the last one and takes 300 or
    // 100 microseconds.
    StepClock clock{.steps = {1000000, 300000, 1000000, 100000}};
    const rkau_debug_desc desc = clock.desc(RKAU_DEBUG_RENDER_TIMES);
    REQUIRE(rkau_debug_enable(mix.get(), &desc) == RKAU_OK);
    // Off until the next update.
    mix.skip(512);
    CHECK(clock.calls == 0);
    mix.update();
    // 512 frames at 48 kHz: 10 calls make the first window of 4800 frames
    // or more.
    for (int call = 0; call < 9; ++call) {
        mix.skip(512);
    }
    CHECK(render_times_of(mix.get()).window_calls == 0);
    mix.skip(512);
    const rkau_debug_render_times times = render_times_of(mix.get());
    CHECK(times.last_frames == 512);
    CHECK(std::abs(times.last_microseconds - 100.0F) < 0.01F);
    CHECK(times.window_calls == 10);
    CHECK(std::abs(times.average_microseconds - 200.0F) < 0.01F);
    CHECK(std::abs(times.max_microseconds - 300.0F) < 0.01F);
    // 512 frames are 10.667 ms of output.
    CHECK(std::abs(times.average_load - 0.01875F) < 1e-5F);
    CHECK(std::abs(times.max_load - 0.028125F) < 1e-5F);
}

TEST_CASE("debug enable gives out of memory when the host has none for the bus levels") {
    MixContext mix;
    REQUIRE(mix.get() != nullptr);
    StepClock clock{.steps = {1000}};
    const rkau_debug_desc desc = clock.desc(RKAU_DEBUG_BUS_LEVELS);
    mix.host.allocator.fail_after(0);
    CHECK(rkau_debug_enable(mix.get(), &desc) == RKAU_ERROR_OUT_OF_MEMORY);
    mix.host.allocator.fail_after(SIZE_MAX);
    // Nothing changed: an enable with the memory works.
    const std::uint64_t memory = memory_of(mix.get(), RKAU_MEMORY_TAG_CONTEXT).current_bytes;
    CHECK(rkau_debug_enable(mix.get(), &desc) == RKAU_OK);
    CHECK(memory_of(mix.get(), RKAU_MEMORY_TAG_CONTEXT).current_bytes > memory);
}

TEST_CASE("debug render times start a new window with a new clock") {
    MixContext mix;
    REQUIRE(mix.get() != nullptr);
    StepClock first{.steps = {1000, 50000}};
    StepClock second{.steps = {1000, 50000}};
    rkau_debug_desc desc = first.desc(RKAU_DEBUG_RENDER_TIMES);
    REQUIRE(rkau_debug_enable(mix.get(), &desc) == RKAU_OK);
    mix.update();
    for (int call = 0; call < 5; ++call) {
        mix.skip(512);
    }
    desc = second.desc(RKAU_DEBUG_RENDER_TIMES);
    REQUIRE(rkau_debug_enable(mix.get(), &desc) == RKAU_OK);
    mix.update();
    // The window counts only the calls with the new clock.
    for (int call = 0; call < 9; ++call) {
        mix.skip(512);
    }
    CHECK(render_times_of(mix.get()).window_calls == 0);
    mix.skip(512);
    CHECK(render_times_of(mix.get()).window_calls == 10);
}

TEST_CASE("debug render times stay at their last values after the part is off") {
    MixContext mix;
    REQUIRE(mix.get() != nullptr);
    StepClock clock{.steps = {1000, 50000}};
    rkau_debug_desc desc = clock.desc(RKAU_DEBUG_RENDER_TIMES);
    REQUIRE(rkau_debug_enable(mix.get(), &desc) == RKAU_OK);
    mix.update();
    mix.skip(4800);
    CHECK(render_times_of(mix.get()).window_calls == 1);
    CHECK(render_times_of(mix.get()).last_frames == 4800);
    desc.flags = 0;
    REQUIRE(rkau_debug_enable(mix.get(), &desc) == RKAU_OK);
    mix.update();
    // The first render call after the update takes the change.
    mix.skip(512);
    const std::size_t calls = clock.calls;
    mix.skip(9600);
    CHECK(clock.calls == calls);
    CHECK(render_times_of(mix.get()).last_frames == 4800);
}

TEST_CASE("debug enable rejects render times with no clock, and unknown flags") {
    MixContext mix;
    REQUIRE(mix.get() != nullptr);
    rkau_debug_desc desc{};
    desc.struct_size = sizeof(desc);
    desc.flags = RKAU_DEBUG_RENDER_TIMES;
    CHECK(rkau_debug_enable(mix.get(), &desc) == RKAU_ERROR_INVALID_ARGUMENT);
    desc.flags = RKAU_DEBUG_ALL + 1;
    CHECK(rkau_debug_enable(mix.get(), &desc) == RKAU_ERROR_INVALID_ARGUMENT);
    desc.flags = 0;
    CHECK(rkau_debug_enable(nullptr, &desc) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_debug_enable(mix.get(), nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    desc.struct_size = 4;
    CHECK(rkau_debug_enable(mix.get(), &desc) == RKAU_ERROR_INVALID_STRUCT_SIZE);
}

namespace {

// The mix and the events of the voice list: music on its own bus, steps on
// the master bus and a quiet 3D sound.
constexpr std::string_view voice_mix = "[bus.music]\nvolume_db = -6\n";
constexpr std::string_view voice_events = R"toml(
[events.music]
sounds = ['one.wav']
bus = 'music'
loop = true
priority = 200
[events.step]
sounds = ['one.wav']
volume_db = -12
loop = true
[events.boom]
sounds = ['one.wav']
volume_db = -30
loop = true
spatial = { attenuation = [[0, 0]] }
)toml";

std::vector<rkau_debug_voice> voices_of(const rkau_context* context, std::uint32_t capacity) {
    std::vector<rkau_debug_voice> rows(capacity);
    if (!rows.empty()) {
        rows[0].struct_size = sizeof(rkau_debug_voice);
    }
    std::uint32_t count = 99;
    CHECK(rkau_debug_get_voices(context, rows.data(), capacity, &count) == RKAU_OK);
    rows.resize(std::min(count, capacity));
    return rows;
}

std::string_view text(const char* data, std::size_t length) {
    return {data, length};
}

rkau_bus_id bus_id(rkau_context* context, std::string_view name) {
    rkau_bus_id bus = 0;
    CHECK(rkau_bus_find(context, name.data(), name.size(), &bus) == RKAU_OK);
    return bus;
}

// The values that a row of the voice list must have.
struct WantedRow {
    rkau_instance instance = 0;
    rkau_instance_state state = 0;
    std::string_view event;
    rkau_bus_id bus = 0;
    std::string_view bus_name;
    std::uint32_t priority = 0;
    std::uint32_t spatial = 0;
    float loudness_db = 0.0F;
    float z = 0.0F;
};

void check_row(rkau_context* context, const rkau_debug_voice& row, const WantedRow& wanted) {
    CHECK(row.instance == wanted.instance);
    CHECK(row.state == wanted.state);
    CHECK(text(row.event_name, row.event_name_length) == wanted.event);
    rkau_event_id event = 0;
    CHECK(rkau_event_find(context, wanted.event.data(), wanted.event.size(), &event) == RKAU_OK);
    CHECK(row.event == event);
    CHECK(row.bus == wanted.bus);
    CHECK(text(row.bus_name, row.bus_name_length) == wanted.bus_name);
    CHECK(row.priority == wanted.priority);
    CHECK(row.spatial == wanted.spatial);
    CHECK(std::abs(row.loudness_db - wanted.loudness_db) < 0.01F);
    CHECK(row.position.z == wanted.z);
    // Real and virtual voices moved on by the 4800 frames of the run.
    CHECK(std::abs(row.play_seconds - 0.1) < 1e-9);
}

} // namespace

TEST_CASE("debug voices: one row for each real and virtual instance") {
    Scene scene(Limits{.voices = 2, .instances = 8}, voice_events, voice_mix);
    REQUIRE(scene.ok());
    StepClock clock{.steps = {1000}};
    const rkau_debug_desc desc = clock.desc(RKAU_DEBUG_PLAY_POSITIONS);
    REQUIRE(rkau_debug_enable(scene.get(), &desc) == RKAU_OK);
    const rkau_instance music = scene.play("music");
    const rkau_instance step = scene.play("step");
    const rkau_instance other_step = scene.play("step");
    const rkau_instance boom = scene.play("boom");
    REQUIRE(scene.last() == RKAU_OK);
    scene.place(boom, 10.0F);
    scene.run(4800);

    const std::vector<rkau_debug_voice> rows = voices_of(scene.get(), 8);
    REQUIRE(rows.size() == 4);
    const rkau_bus_id music_bus = bus_id(scene.get(), "music");
    const rkau_bus_id master_bus = bus_id(scene.get(), "master");
    const std::array<WantedRow, 4> wanted{
        WantedRow{
            .instance = music,
            .state = RKAU_INSTANCE_STATE_PLAYING,
            .event = "music",
            .bus = music_bus,
            .bus_name = "music",
            .priority = 200,
            .spatial = 0,
            .loudness_db = -6.0F,
            .z = 0.0F,
        },
        WantedRow{
            .instance = step,
            .state = RKAU_INSTANCE_STATE_PLAYING,
            .event = "step",
            .bus = master_bus,
            .bus_name = "master",
            .priority = 128,
            .spatial = 0,
            .loudness_db = -12.0F,
            .z = 0.0F,
        },
        WantedRow{
            .instance = other_step,
            .state = RKAU_INSTANCE_STATE_VIRTUAL,
            .event = "step",
            .bus = master_bus,
            .bus_name = "master",
            .priority = 128,
            .spatial = 0,
            .loudness_db = -12.0F,
            .z = 0.0F,
        },
        WantedRow{
            .instance = boom,
            .state = RKAU_INSTANCE_STATE_VIRTUAL,
            .event = "boom",
            .bus = master_bus,
            .bus_name = "master",
            .priority = 128,
            .spatial = 1,
            .loudness_db = -30.0F,
            .z = -10.0F,
        },
    };
    for (std::size_t index = 0; index < wanted.size(); ++index) {
        check_row(scene.get(), rows[index], wanted.at(index));
    }
}

TEST_CASE("debug voices: count past the capacity, paused bus, and play positions off") {
    Scene scene(Limits{.voices = 2, .instances = 8}, voice_events, voice_mix);
    REQUIRE(scene.ok());
    static_cast<void>(scene.play("music"));
    static_cast<void>(scene.play("step"));
    static_cast<void>(scene.play("step"));
    scene.pause("music", true);
    scene.run(4800);
    std::vector<rkau_debug_voice> rows(3);
    rows[0].struct_size = sizeof(rkau_debug_voice);
    rows[2].instance = 77;
    std::uint32_t count = 0;
    REQUIRE(rkau_debug_get_voices(scene.get(), rows.data(), 2, &count) == RKAU_OK);
    CHECK(count == 3);
    CHECK(rows[0].loudness_db == RKAU_DEBUG_SILENCE_DB);
    // The step plays, but play positions are off.
    CHECK(rows[1].state == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(rows[1].play_seconds == 0.0);
    CHECK(rows[2].instance == 77);
    REQUIRE(rkau_debug_get_voices(scene.get(), nullptr, 0, &count) == RKAU_OK);
    CHECK(count == 3);
}

TEST_CASE("debug voices: a new instance in a used slot starts at play position 0") {
    Scene scene(Limits{.voices = 2, .instances = 1}, voice_events, voice_mix);
    REQUIRE(scene.ok());
    StepClock clock{.steps = {1000}};
    const rkau_debug_desc desc = clock.desc(RKAU_DEBUG_PLAY_POSITIONS);
    REQUIRE(rkau_debug_enable(scene.get(), &desc) == RKAU_OK);
    const rkau_instance first = scene.play("step");
    scene.run(4800);
    scene.stop(first);
    scene.run(1536);
    const rkau_instance second = scene.play("step");
    REQUIRE(scene.last() == RKAU_OK);
    scene.update();
    const std::vector<rkau_debug_voice> rows = voices_of(scene.get(), 1);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].instance == second);
    CHECK(rows[0].play_seconds == 0.0);
}

TEST_CASE("debug voices: play positions of sounds that decode while they play") {
    Scene scene(Limits{.voices = 4, .instances = 8}, loops);
    REQUIRE(scene.ok());
    StepClock clock{.steps = {1000}};
    const rkau_debug_desc desc = clock.desc(RKAU_DEBUG_PLAY_POSITIONS);
    REQUIRE(rkau_debug_enable(scene.get(), &desc) == RKAU_OK);
    const rkau_instance ogg = scene.play("ogg");
    const rkau_instance stream = scene.play("stream");
    REQUIRE(scene.last() == RKAU_OK);
    scene.run(4800);
    const std::vector<rkau_debug_voice> rows = voices_of(scene.get(), 8);
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].instance == ogg);
    CHECK(rows[1].instance == stream);
    for (const rkau_debug_voice& row : rows) {
        CHECK(std::abs(row.play_seconds - 0.1) < 0.011);
    }
}

TEST_CASE("debug voices: the play position of a Vorbis stream starts again at a loop") {
    Scene scene(Limits{.voices = 4, .instances = 8},
                "[events.music]\nsounds = ['loop.ogg']\nload = 'stream'\nloop = true\n");
    REQUIRE(scene.ok());
    StepClock clock{.steps = {1000}};
    const rkau_debug_desc desc = clock.desc(RKAU_DEBUG_PLAY_POSITIONS);
    REQUIRE(rkau_debug_enable(scene.get(), &desc) == RKAU_OK);
    scene.play("music");
    REQUIRE(scene.last() == RKAU_OK);
    // loop.ogg has 12000 frames at 48 kHz: after 30000 frames, the third
    // pass is at 6000.
    scene.run(30000);
    const std::vector<rkau_debug_voice> rows = voices_of(scene.get(), 8);
    REQUIRE(rows.size() == 1);
    CHECK(std::abs(rows[0].play_seconds - 0.125) < 0.011);
}

namespace {

// Reads the bus names of the voice list at each diagnostic.
struct BusNamesAtDiagnostics {
    rkau_context* context = nullptr;
    std::vector<std::string> names;

    static void report(void* user_data, const rkau_diagnostic* /*diagnostic*/) {
        auto* self = static_cast<BusNamesAtDiagnostics*>(user_data);
        if (self->context == nullptr) {
            return;
        }
        for (const rkau_debug_voice& row : voices_of(self->context, 4)) {
            self->names.emplace_back(row.bus_name, row.bus_name_length);
        }
    }
};

} // namespace

TEST_CASE("debug voices in a diagnostic of a mix reload name the bus of the instance") {
    rakit::test::TestHost host;
    host.files.add("tone.wav", rakit::test::flat_wav(48000, 0.5));
    host.files.add("events.toml", "[events.tone]\nsounds = ['tone.wav']\nbus = 'music'\n");
    host.files.add("mix.toml", "[bus.music]\n[bus.sfx]\n");
    BusNamesAtDiagnostics reader;
    rkau_context_desc desc = host.context_desc();
    desc.diagnostics =
        rkau_diagnostic_callback{.user_data = &reader, .report = &BusNamesAtDiagnostics::report};
    rkau_context* context = nullptr;
    REQUIRE(rkau_context_create(&desc, &context) == RKAU_OK);
    REQUIRE(rkau_mix_load(context, "mix.toml", 8) == RKAU_OK);
    REQUIRE(rkau_event_file_load(context, "events.toml", 11) == RKAU_OK);
    rkau_event_id event = 0;
    REQUIRE(rkau_event_find(context, "tone", 4, &event) == RKAU_OK);
    REQUIRE(rkau_event_play(context, event, nullptr) == RKAU_OK);
    REQUIRE(rkau_context_update(context, 0.0F) == RKAU_OK);
    // The music bus goes, so the event plays on the master bus, with a
    // warning; sfx takes the index of music.
    host.files.add("mix.toml", "[bus.sfx]\nunknown_key = 1\n");
    reader.context = context;
    CHECK(rkau_file_changed(context, "mix.toml", 8) == RKAU_OK);
    reader.context = nullptr;
    CHECK(!reader.names.empty());
    for (const std::string& name : reader.names) {
        CHECK(name != "sfx");
    }
    rkau_context_destroy(context);
}

TEST_CASE("debug voices: argument errors") {
    Scene scene(Limits(), voice_events, voice_mix);
    REQUIRE(scene.ok());
    static_cast<void>(scene.play("music"));
    rkau_debug_voice row{};
    row.struct_size = sizeof(row);
    std::uint32_t count = 5;
    CHECK(rkau_debug_get_voices(nullptr, &row, 1, &count) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(count == 0);
    CHECK(rkau_debug_get_voices(scene.get(), &row, 1, nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    count = 5;
    CHECK(rkau_debug_get_voices(scene.get(), nullptr, 1, &count) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(count == 0);
    row.struct_size = 4;
    count = 5;
    CHECK(rkau_debug_get_voices(scene.get(), &row, 1, &count) == RKAU_ERROR_INVALID_STRUCT_SIZE);
    CHECK(count == 0);
}

namespace {

rkau_debug_bus_levels levels_of(const rkau_context* context, rkau_bus_id bus) {
    rkau_debug_bus_levels levels{};
    levels.struct_size = sizeof(levels);
    CHECK(rkau_debug_get_bus_levels(context, bus, &levels) == RKAU_OK);
    return levels;
}

float peak_at(const rkau_debug_bus_levels& levels, std::size_t channel) {
    return std::span(levels.peak)[channel];
}

float rms_at(const rkau_debug_bus_levels& levels, std::size_t channel) {
    return std::span(levels.rms)[channel];
}

// Checks the levels of a 1 kHz sine of `amplitude` on both channels.
void check_sine(const rkau_debug_bus_levels& levels, double amplitude) {
    CHECK(levels.channel_count == 2);
    for (std::size_t channel = 0; channel < 2; ++channel) {
        CHECK(std::abs(static_cast<double>(peak_at(levels, channel)) - amplitude) < 1e-4);
        CHECK(std::abs(static_cast<double>(rms_at(levels, channel)) -
                       (amplitude / std::sqrt(2.0))) < 1e-4);
    }
    CHECK(peak_at(levels, 2) == 0.0F);
}

// A context that plays the 1 kHz sine of 0.5 "tone" with the mix `mix_file`,
// and the bus levels on.
struct LevelScene {
    MixContext mix;
    StepClock clock{.steps = {1000}};

    explicit LevelScene(std::string_view mix_file, std::string_view events = one_event) {
        REQUIRE(mix.get() != nullptr);
        REQUIRE(mix.load_mix(mix_file) == RKAU_OK);
        REQUIRE(mix.load_events(events) == RKAU_OK);
        const rkau_debug_desc desc = clock.desc(RKAU_DEBUG_BUS_LEVELS);
        REQUIRE(rkau_debug_enable(mix.get(), &desc) == RKAU_OK);
        tone = mix.play("tone");
        mix.update();
    }

    rkau_instance tone = 0;
};

} // namespace

TEST_CASE("debug bus levels: peak and RMS of a sine at -6 dB on a bus and the master bus") {
    const LevelScene scene("[bus.music]\nvolume_db = -6\n[bus.quiet]\n");
    const rkau_bus_id music = scene.mix.bus("music");
    scene.mix.skip(4800);
    const double amplitude = 0.5 * std::pow(10.0, -6.0 / 20.0);
    check_sine(levels_of(scene.mix.get(), music), amplitude);
    check_sine(levels_of(scene.mix.get(), scene.mix.bus("master")), amplitude);
    CHECK(rms_at(levels_of(scene.mix.get(), scene.mix.bus("quiet")), 0) == 0.0F);
}

TEST_CASE("debug bus levels change only at the end of a window") {
    const LevelScene scene(one_bus);
    const rkau_bus_id music = scene.mix.bus("music");
    scene.mix.skip(4800);
    rkau_instance_stop(scene.mix.get(), scene.tone, 0.0F);
    scene.mix.update();
    scene.mix.skip(4799);
    CHECK(rms_at(levels_of(scene.mix.get(), music), 0) > 0.1F);
    scene.mix.skip(1);
    CHECK(rms_at(levels_of(scene.mix.get(), music), 0) < 0.05F);
}

TEST_CASE("debug bus levels of the master bus are after the limiter") {
    const LevelScene scene("[bus.master.limiter]\nceiling_db = -12\n",
                           "[events.tone]\nsounds = ['tone.wav']\n");
    scene.mix.skip(9600);
    const rkau_debug_bus_levels levels = levels_of(scene.mix.get(), scene.mix.bus("master"));
    CHECK(peak_at(levels, 0) <= std::pow(10.0F, -12.0F / 20.0F) + 1e-4F);
    CHECK(peak_at(levels, 0) > 0.1F);
}

TEST_CASE("debug bus levels stay after the part is off, and are 0 before it is on") {
    LevelScene scene(one_bus);
    const rkau_bus_id music = scene.mix.bus("music");
    rkau_debug_desc desc = scene.clock.desc(0);
    REQUIRE(rkau_debug_enable(scene.mix.get(), &desc) == RKAU_OK);
    scene.mix.update();
    scene.mix.skip(9600);
    CHECK(levels_of(scene.mix.get(), music).channel_count == 2);
    CHECK(peak_at(levels_of(scene.mix.get(), music), 0) == 0.0F);
    desc.flags = RKAU_DEBUG_BUS_LEVELS;
    REQUIRE(rkau_debug_enable(scene.mix.get(), &desc) == RKAU_OK);
    scene.mix.update();
    scene.mix.skip(4800);
    const float peak = peak_at(levels_of(scene.mix.get(), music), 0);
    CHECK(peak > 0.2F);
    desc.flags = 0;
    REQUIRE(rkau_debug_enable(scene.mix.get(), &desc) == RKAU_OK);
    scene.mix.update();
    scene.mix.skip(9600);
    CHECK(peak_at(levels_of(scene.mix.get(), music), 0) == peak);
}

TEST_CASE("debug bus levels: the peak of a negative signal") {
    MixContext mix;
    REQUIRE(mix.get() != nullptr);
    mix.host.files.add("minus.wav", rakit::test::flat_wav(48000, -0.5));
    REQUIRE(mix.load_mix(one_bus) == RKAU_OK);
    REQUIRE(mix.load_events("[events.minus]\nsounds = ['minus.wav']\n") == RKAU_OK);
    StepClock clock{.steps = {1000}};
    const rkau_debug_desc desc = clock.desc(RKAU_DEBUG_BUS_LEVELS);
    REQUIRE(rkau_debug_enable(mix.get(), &desc) == RKAU_OK);
    static_cast<void>(mix.play("minus"));
    mix.update();
    mix.skip(4800);
    CHECK(std::abs(peak_at(levels_of(mix.get(), mix.bus("master")), 0) - 0.5F) < 1e-3F);
}

TEST_CASE("debug bus levels after a mix reload are of the new buses only") {
    LevelScene scene(one_bus);
    // One window, and half of the next one, of the tone on music.
    scene.mix.skip(7200);
    CHECK(peak_at(levels_of(scene.mix.get(), scene.mix.bus("music")), 0) > 0.1F);
    // quiet takes the index of music, and the tone goes to master.
    scene.mix.host.files.add("mix.toml", "[bus.quiet]\n");
    REQUIRE(rkau_file_changed(scene.mix.get(), "mix.toml", 8) == RKAU_OK);
    scene.mix.update();
    const rkau_bus_id quiet = scene.mix.bus("quiet");
    scene.mix.skip(512);
    CHECK(peak_at(levels_of(scene.mix.get(), quiet), 0) == 0.0F);
    scene.mix.skip(4288);
    CHECK(peak_at(levels_of(scene.mix.get(), quiet), 0) == 0.0F);
    // The first window of the new mix.
    scene.mix.skip(512);
    CHECK(peak_at(levels_of(scene.mix.get(), quiet), 0) == 0.0F);
    CHECK(peak_at(levels_of(scene.mix.get(), scene.mix.bus("master")), 0) > 0.1F);
}

TEST_CASE("debug bus levels on again start a new window") {
    LevelScene scene(one_bus);
    const rkau_bus_id music = scene.mix.bus("music");
    scene.mix.skip(2400);
    rkau_debug_desc desc = scene.clock.desc(0);
    REQUIRE(rkau_debug_enable(scene.mix.get(), &desc) == RKAU_OK);
    rkau_instance_stop(scene.mix.get(), scene.tone, 0.0F);
    scene.mix.update();
    scene.mix.skip(512);
    const std::uint64_t memory = memory_of(scene.mix.get(), RKAU_MEMORY_TAG_CONTEXT).current_bytes;
    desc.flags = RKAU_DEBUG_BUS_LEVELS;
    REQUIRE(rkau_debug_enable(scene.mix.get(), &desc) == RKAU_OK);
    // The memory of the levels stays from the first enable.
    CHECK(memory_of(scene.mix.get(), RKAU_MEMORY_TAG_CONTEXT).current_bytes == memory);
    scene.mix.update();
    // The half window of the tone before the part was off does not count.
    scene.mix.skip(4800);
    CHECK(levels_of(scene.mix.get(), music).channel_count == 2);
    CHECK(peak_at(levels_of(scene.mix.get(), music), 0) == 0.0F);
}

TEST_CASE("debug bus levels: argument errors") {
    const LevelScene scene(one_bus);
    rkau_debug_bus_levels levels{};
    levels.struct_size = sizeof(levels);
    levels.channel_count = 7;
    CHECK(rkau_debug_get_bus_levels(scene.mix.get(), 99, &levels) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(levels.channel_count == 0);
    CHECK(rkau_debug_get_bus_levels(scene.mix.get(), 0, &levels) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_debug_get_bus_levels(nullptr, 1, &levels) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_debug_get_bus_levels(scene.mix.get(), 1, nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    levels.struct_size = 4;
    CHECK(rkau_debug_get_bus_levels(scene.mix.get(), 1, &levels) == RKAU_ERROR_INVALID_STRUCT_SIZE);
}
