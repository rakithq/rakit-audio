// Stress test of the two thread roles: a game thread plays, stops and
// updates while an audio thread renders. CI runs it with ThreadSanitizer.
#include "golden_wav.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using rakit::test::TestHost;

namespace {

// Renders blocks until `stop` is true. Counts the samples that are not
// finite and the blocks that it rendered.
void render_until(rkau_context* context, const std::atomic<bool>& stop,
                  std::atomic<std::size_t>& bad_samples, std::atomic<std::size_t>& blocks) {
    std::vector<float> block(std::size_t{256} * 2);
    while (!stop.load(std::memory_order_acquire)) {
        if (rkau_context_render(context, block.data(), 256) != RKAU_OK) {
            bad_samples.fetch_add(1);
        }
        for (const float sample : block) {
            if (!std::isfinite(sample)) {
                bad_samples.fetch_add(1);
            }
        }
        blocks.fetch_add(1, std::memory_order_relaxed);
    }
}

// The game thread: plays, stops and updates for at least 4000 steps, and
// on until the audio thread rendered 2000 blocks, so that the two threads
// overlap on each machine. Keeps the last handles in `recent`. Gives the
// count of results that are not allowed.
std::size_t play_and_stop(rkau_context* context, rkau_event_id event,
                          const std::atomic<std::size_t>& blocks,
                          std::vector<rkau_instance>& recent) {
    std::size_t unexpected_results = 0;
    for (std::size_t step = 0; step < 4000 || blocks.load(std::memory_order_relaxed) < 2000;
         ++step) {
        rkau_instance instance = 0;
        const rkau_result played = rkau_event_play(context, event, &instance);
        if (played == RKAU_OK) {
            recent[step % recent.size()] = instance;
        } else if (played != RKAU_ERROR_POOL_FULL) {
            ++unexpected_results;
        }
        if (step % 3 == 0) {
            const rkau_instance target = recent[(step / 3) % recent.size()];
            const float fade = static_cast<float>(step % 5) * 0.001F;
            const rkau_result stopped = rkau_instance_stop(context, target, fade);
            if (target != 0 && stopped != RKAU_OK && stopped != RKAU_ERROR_STALE_HANDLE) {
                ++unexpected_results;
            }
        }
        if (rkau_context_update(context, 1.0F / 60.0F) != RKAU_OK) {
            ++unexpected_results;
        }
        if (step % 64 == 0) {
            std::this_thread::yield();
        }
    }
    return unexpected_results;
}

// Stops all `instances`, then updates until each one ended, while the audio
// thread still renders. Gives false when they did not end in time.
bool stop_and_wait(rkau_context* context, const std::vector<rkau_instance>& instances) {
    for (const rkau_instance instance : instances) {
        rkau_instance_stop(context, instance, 0.0F);
    }
    // Up to 30 seconds, for a slow sanitizer job on a busy machine.
    for (int round = 0; round < 30000; ++round) {
        rkau_context_update(context, 0.0F);
        bool all_ended = true;
        for (const rkau_instance instance : instances) {
            if (instance != 0 &&
                rkau_instance_stop(context, instance, 0.0F) != RKAU_ERROR_STALE_HANDLE) {
                all_ended = false;
            }
        }
        if (all_ended) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

} // namespace

TEST_CASE("thread stress: the game thread plays and stops while the audio thread renders") {
    TestHost host;
    const std::optional<std::string> tone = rakit::test::read_file_bytes(
        std::string(RAKIT_AUDIO_GOLDEN_DIR) + "/input_tone_16bit_mono.wav");
    REQUIRE(tone.has_value());
    host.files.add("events.toml", "[events.tone]\nsounds = ['tone.wav']\n");
    host.files.add("tone.wav", *tone);
    rkau_context_desc desc = host.context_desc();
    // Small pools and a small queue, so that the full cases happen often.
    desc.max_voices = 16;
    desc.max_instances = 32;
    desc.max_commands = 8;
    rkau_context* context = nullptr;
    REQUIRE(rkau_context_create(&desc, &context) == RKAU_OK);
    REQUIRE(rkau_event_file_load(context, "events.toml", 11) == RKAU_OK);
    rkau_event_id event = 0;
    REQUIRE(rkau_event_find(context, "tone", 4, &event) == RKAU_OK);

    std::atomic<bool> stop{false};
    std::atomic<std::size_t> bad_samples{0};
    std::atomic<std::size_t> blocks{0};
    std::thread audio(render_until, context, std::cref(stop), std::ref(bad_samples),
                      std::ref(blocks));

    std::vector<rkau_instance> recent(8);
    const std::size_t unexpected_results = play_and_stop(context, event, blocks, recent);
    const bool all_ended = stop_and_wait(context, recent);
    stop.store(true, std::memory_order_release);
    audio.join();

    CHECK(unexpected_results == 0);
    CHECK(bad_samples.load() == 0);
    CHECK(blocks.load() > 0);
    CHECK(all_ended);
    rkau_context_destroy(context);
    CHECK(host.allocator.live_allocations() == 0);
}
