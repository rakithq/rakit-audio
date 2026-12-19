// Tests of the debug tools of rakit_audio_debug.h: memory, pools, counters,
// the voice list, bus levels and render times.
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_test.hpp"
#include "scene.hpp"
#include "test_host.hpp"

#include <string_view>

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
    CHECK(rkau_debug_get_pool(scene.get(), RKAU_DEBUG_POOL_INSTANCES, &use) ==
          RKAU_ERROR_INVALID_STRUCT_SIZE);
    rkau_debug_memory memory{};
    memory.struct_size = sizeof(memory);
    memory.peak_bytes = 7;
    CHECK(rkau_debug_get_memory(scene.get(), RKAU_MEMORY_TAG_PLUGIN + 1, &memory) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(memory.peak_bytes == 0);
    CHECK(rkau_debug_get_memory(nullptr, RKAU_MEMORY_TAG_SOUND, &memory) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    memory.struct_size = sizeof(memory) - 1;
    CHECK(rkau_debug_get_memory(scene.get(), RKAU_MEMORY_TAG_SOUND, &memory) ==
          RKAU_ERROR_INVALID_STRUCT_SIZE);
    rkau_debug_counters counters{};
    counters.struct_size = sizeof(counters);
    CHECK(rkau_debug_get_counters(nullptr, &counters) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_debug_get_counters(scene.get(), nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    counters.struct_size = 4;
    CHECK(rkau_debug_get_counters(scene.get(), &counters) == RKAU_ERROR_INVALID_STRUCT_SIZE);
}
