// Stress test of the thread roles: a game thread plays, stops and updates
// while an audio thread renders, and a third thread completes stream reads.
// CI runs it with ThreadSanitizer.
#include "golden_audio.hpp"
#include "golden_wav.hpp"
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_test.hpp"
#include "test_host.hpp"
#include "wav_bytes.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using rakit::test::MemoryStreams;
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

// The ids of the events `names`, or 0 for one that does not exist.
std::vector<rkau_event_id> find_events(rkau_context* context,
                                       const std::vector<std::string_view>& names) {
    std::vector<rkau_event_id> events;
    for (const std::string_view name : names) {
        rkau_event_id event = 0;
        rkau_event_find(context, name.data(), name.size(), &event);
        events.push_back(event);
    }
    return events;
}

// The game thread of the stream stress test: plays the `events` in turns, from
// the start or from another place, reads the play positions, ends the loops of
// some, stops some, and
// updates, until the audio thread rendered enough blocks. Gives the count of
// results that are not allowed.
std::size_t play_and_stop_streams(rkau_context* context, const std::vector<rkau_event_id>& events,
                                  const std::atomic<std::size_t>& blocks,
                                  std::vector<rkau_instance>& recent) {
    std::size_t unexpected_results = 0;
    for (std::size_t step = 0; step < 3000 || blocks.load(std::memory_order_relaxed) < 1500;
         ++step) {
        rkau_instance instance = 0;
        const double start_seconds = static_cast<double>(step % 5) * 0.13;
        const rkau_result played =
            rkau_event_play_at(context, events[step % events.size()], start_seconds, &instance);
        if (played == RKAU_OK) {
            recent[step % recent.size()] = instance;
        } else if (played != RKAU_ERROR_POOL_FULL) {
            ++unexpected_results;
        }
        double seconds = 0.0;
        const rkau_result read =
            rkau_instance_get_play_position(context, recent[(step / 3) % recent.size()], &seconds);
        if ((read != RKAU_OK && read != RKAU_ERROR_STALE_HANDLE &&
             read != RKAU_ERROR_INVALID_ARGUMENT) ||
            seconds < 0.0) {
            ++unexpected_results;
        }
        if (step % 5 == 0) {
            // It does nothing for an instance with no loop.
            const rkau_result left =
                rkau_instance_end_loop(context, recent[(step / 5) % recent.size()]);
            if (left != RKAU_OK && left != RKAU_ERROR_STALE_HANDLE &&
                left != RKAU_ERROR_INVALID_ARGUMENT) {
                ++unexpected_results;
            }
        }
        if (step % 7 == 0) {
            const rkau_result stopped =
                rkau_instance_stop(context, recent[(step / 7) % recent.size()], 0.001F);
            if (stopped != RKAU_OK && stopped != RKAU_ERROR_STALE_HANDLE &&
                stopped != RKAU_ERROR_INVALID_ARGUMENT) {
                ++unexpected_results;
            }
        }
        if (rkau_context_update(context, 1.0F / 60.0F) != RKAU_OK) {
            ++unexpected_results;
        }
        if (step % 16 == 0) {
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    }
    return unexpected_results;
}

// The game thread of the stress test of files by path: plays the files of
// `paths` in turns, in each load mode, reads their lengths, and stops some, until
// the audio thread rendered enough blocks. Gives the count of results that are
// not allowed.
std::size_t play_and_stop_files(rkau_context* context, const std::vector<std::string>& paths,
                                const std::atomic<std::size_t>& blocks,
                                std::vector<rkau_instance>& recent) {
    std::size_t unexpected_results = 0;
    const auto is_allowed = [](rkau_result result) {
        // The handle 0 is an invalid argument.
        return result == RKAU_OK || result == RKAU_ERROR_STALE_HANDLE ||
               result == RKAU_ERROR_INVALID_ARGUMENT;
    };
    for (std::size_t step = 0; step < 3000 || blocks.load(std::memory_order_relaxed) < 1500;
         ++step) {
        const std::string& path = paths[step % paths.size()];
        rkau_file_play_desc desc{};
        desc.struct_size = sizeof(desc);
        desc.path = path.data();
        desc.path_length = path.size();
        desc.load_mode = static_cast<rkau_load_mode>((step / 2) % 3);
        desc.loop = step % 4 == 0 ? 1U : 0U;
        desc.start_seconds = static_cast<double>(step % 5) * 0.13;
        rkau_instance instance = 0;
        const rkau_result played = rkau_file_play(context, &desc, &instance);
        if (played == RKAU_OK) {
            recent[step % recent.size()] = instance;
        } else if (played != RKAU_ERROR_POOL_FULL) {
            ++unexpected_results;
        }
        double seconds = 0.0;
        rkau_length_kind kind = RKAU_LENGTH_UNKNOWN;
        const rkau_instance target = recent[(step / 3) % recent.size()];
        if (!is_allowed(rkau_instance_get_length(context, target, &seconds, &kind)) ||
            seconds < 0.0 || seconds > 10.0) {
            ++unexpected_results;
        }
        if (step % 3 == 0 && !is_allowed(rkau_instance_stop(context, target, 0.001F))) {
            ++unexpected_results;
        }
        if (rkau_context_update(context, 1.0F / 60.0F) != RKAU_OK) {
            ++unexpected_results;
        }
        if (step % 16 == 0) {
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    }
    return unexpected_results;
}

// The game thread of the parameter stress test: plays `event` now and
// then, sets the two `params` of the recent instances at each step, stops
// some, and updates, until the audio thread rendered enough blocks. Gives
// the count of results that are not allowed.
std::size_t play_and_set_params(rkau_context* context, rkau_event_id event,
                                std::array<rkau_param_id, 2> params,
                                const std::atomic<std::size_t>& blocks,
                                std::vector<rkau_instance>& recent) {
    std::size_t unexpected_results = 0;
    for (std::size_t step = 0; step < 4000 || blocks.load(std::memory_order_relaxed) < 2000;
         ++step) {
        if (step % 5 == 0) {
            rkau_instance instance = 0;
            const rkau_result played = rkau_event_play(context, event, &instance);
            if (played == RKAU_OK) {
                recent[(step / 5) % recent.size()] = instance;
            } else if (played != RKAU_ERROR_POOL_FULL) {
                ++unexpected_results;
            }
        }
        for (std::size_t index = 0; index < recent.size(); ++index) {
            const auto value = static_cast<float>(((step * 7) + (index * 3)) % 11) / 10.0F;
            const rkau_result set =
                rkau_instance_set_param(context, recent[index], params.at(index % 2), value);
            if (recent[index] != 0 && set != RKAU_OK && set != RKAU_ERROR_STALE_HANDLE) {
                ++unexpected_results;
            }
        }
        if (step % 13 == 0) {
            rkau_instance_stop(context, recent[(step / 13) % recent.size()], 0.002F);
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

// A piece of music with the name and the load mode `mode`. Its sections have
// two layers and 12000 frames: "one" goes on to "two", and "three" plays once.
// The second layer follows the parameter "danger" up to `volume_db`.
std::string music_piece(std::string_view mode, std::string_view volume_db) {
    const std::string table = "[music." + std::string(mode);
    std::string toml = table + "]\nbpm = 240\nbeats_per_bar = 1\nload = '" + std::string(mode);
    toml += "'\nparams.danger = { range = [0, 1], smoothing = 0.05 }\n";
    std::string layers = "bars = 1\nlayers = [{ sound = 'music.ogg' }, { sound = 'music.ogg', ";
    layers.append("curves = [{ param = 'danger', target = 'volume_db', points = [[0, -96], [1, ");
    layers.append(volume_db).append("]] }] }]\n");
    for (const std::string_view section : {
             "one]\nnext = 'two'\nchange_at = 'now'\n",
             "two]\nchange_at = 'end'\nfade_out = 0\n",
             "three]\nloop = false\nfade_in = 0.01\nfade_out = 0.01\n",
         }) {
        toml.append(table).append(".sections.").append(section).append(layers);
    }
    return toml;
}

// An event file with an event and a piece for each load mode.
std::string music_file(std::string_view volume_db) {
    return "[events.beep]\nsounds = ['music.ogg']\nstart_at = 'half_beat'\n" +
           music_piece("stream", volume_db) + music_piece("compressed", volume_db) +
           music_piece("decoded", volume_db);
}

std::uint64_t steady_nanoseconds(void* /*user_data*/) {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

// Reads the beat, and gives true when its values come from one render call: each
// section of music_piece() has one beat.
bool has_whole_beat(const rkau_context* context) {
    rkau_music_beat beat{};
    beat.struct_size = sizeof(beat);
    if (rkau_music_get_beat(context, steady_nanoseconds(nullptr), &beat) != RKAU_OK) {
        return false;
    }
    if (beat.section == 0) {
        return beat.bpm == 0.0;
    }
    return beat.bpm == 240.0 && beat.bar == 1 && beat.beat == 1 && beat.beats_per_bar == 1;
}

// The game thread of the music stress test: plays the pieces in turns, moves
// their parameter, loads their file again with other volumes, stops the music,
// reads the beat, and plays `event` next to it, until the audio thread rendered
// enough blocks. Gives the count of results that are not allowed.
std::size_t play_and_stop_music(TestHost& host, rkau_context* context,
                                const std::vector<rkau_music_id>& pieces, rkau_event_id event,
                                const std::atomic<std::size_t>& blocks) {
    std::size_t unexpected_results = 0;
    rkau_param_id danger = 0;
    const auto count = [&unexpected_results](rkau_result result) {
        if (result != RKAU_OK && result != RKAU_ERROR_POOL_FULL) {
            ++unexpected_results;
        }
    };
    count(rkau_param_find(context, "danger", 6, &danger));
    for (std::size_t step = 0; step < 3000 || blocks.load(std::memory_order_relaxed) < 1500;
         ++step) {
        if (step % 4 == 0) {
            const rkau_music_id piece = pieces[(step / 12) % pieces.size()];
            const std::string_view name = std::array{"one", "two", "three"}.at((step / 4) % 3);
            rkau_music_section_id section = 0;
            count(rkau_music_find_section(context, piece, name.data(), name.size(), &section));
            count(rkau_music_play(context, piece, section));
            count(
                rkau_music_set_param(context, piece, danger, static_cast<float>(step % 3) * 0.5F));
        }
        if (step % 50 == 0) {
            host.files.add("events.toml", music_file(step % 100 == 0 ? "-6" : "0"));
            count(rkau_file_changed(context, "events.toml", 11));
        }
        if (step % 45 == 0) {
            count(rkau_music_stop(context, static_cast<float>(step % 3) * 0.002F));
        }
        if (step % 7 == 0) {
            count(rkau_event_play(context, event, nullptr));
        }
        if (step % 31 == 0) {
            count(rkau_bus_set_paused(context, 1, step % 2 == 0 ? 1 : 0));
        }
        count(rkau_context_update(context, 1.0F / 60.0F));
        unexpected_results += has_whole_beat(context) ? 0U : 1U;
        if (step % 16 == 0) {
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    }
    count(rkau_bus_set_paused(context, 1, 0));
    count(rkau_bus_stop_all(context, 1, 0.0F));
    return unexpected_results;
}

// Updates until no instance plays any more, while the audio thread still
// renders. Gives false when that did not happen in time.
bool wait_for_no_instance(rkau_context* context) {
    // Up to 30 seconds, for a slow sanitizer job on a busy machine.
    for (int round = 0; round < 30000; ++round) {
        rkau_context_update(context, 0.0F);
        std::uint32_t count = 0;
        if (rkau_debug_get_voices(context, nullptr, 0, &count) == RKAU_OK && count == 0) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

// Updates until the host completed its last stream reads and the context
// could be destroyed. Gives false when that did not happen in time.
bool destroy_when_reads_are_done(rkau_context* context) {
    // Up to 30 seconds, for a slow sanitizer job on a busy machine.
    for (int round = 0; round < 30000; ++round) {
        rkau_context_update(context, 0.0F);
        if (rkau_context_destroy(context) == RKAU_OK) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

// Renders `count` blocks of 256 frames at the pace of a device at 48,000
// frames per second, counts the blocks with sound, then sets `done`.
void render_at_device_pace(rkau_context* context, int count, std::atomic<std::size_t>& loud_blocks,
                           std::atomic<bool>& done) {
    std::vector<float> block(std::size_t{256} * 2);
    auto next = std::chrono::steady_clock::now();
    for (int index = 0; index < count; ++index) {
        rkau_context_render(context, block.data(), 256);
        if (rakit::test::peak(block) > 0.05F) {
            loud_blocks.fetch_add(1, std::memory_order_relaxed);
        }
        next += std::chrono::microseconds(5333);
        std::this_thread::sleep_until(next);
    }
    done.store(true, std::memory_order_release);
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

namespace {

// Plays, loops and stops streams of the file `music` while the audio thread
// renders and a third thread completes the reads.
void check_stream_threads(const std::string& music) {
    TestHost host;
    REQUIRE(!music.empty());
    host.files.add("events.toml", "[events.once]\nsounds = ['music']\nload = 'stream'\n"
                                  "[events.loop]\nsounds = ['music']\nload = 'stream'\n"
                                  "loop = true\n"
                                  "[events.part]\nsounds = ['music']\nload = 'stream'\n"
                                  "loop = true\nloop_start = 5000\nloop_end = 20000\n"
                                  "[events.now]\nsounds = ['music']\nload = 'stream'\n"
                                  "loop = true\nloop_start = 5000\nloop_end = 20000\n"
                                  "loop_exit = 'now'\nloop_exit_fade = 0.02\n");
    host.streams.add("music", music);
    host.streams.set_mode(MemoryStreams::Mode::threaded);
    rkau_context_desc desc = host.context_desc();
    // Small blocks and few streams, so that reads, full pools and late
    // blocks happen often.
    desc.max_streams = 4;
    desc.max_voices = 8;
    desc.max_instances = 16;
    desc.max_commands = 8;
    desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    rkau_context* context = nullptr;
    REQUIRE(rkau_context_create(&desc, &context) == RKAU_OK);
    REQUIRE(rkau_event_file_load(context, "events.toml", 11) == RKAU_OK);
    const std::vector<rkau_event_id> events = find_events(context, {"once", "loop", "part", "now"});

    std::atomic<bool> stop{false};
    std::atomic<std::size_t> bad_samples{0};
    std::atomic<std::size_t> blocks{0};
    std::thread audio(render_until, context, std::cref(stop), std::ref(bad_samples),
                      std::ref(blocks));
    std::vector<rkau_instance> recent(4);
    const std::size_t unexpected_results = play_and_stop_streams(context, events, blocks, recent);
    const bool all_ended = stop_and_wait(context, recent);
    stop.store(true, std::memory_order_release);
    audio.join();
    // The host completes its last reads, then the context can go.
    const bool destroyed = destroy_when_reads_are_done(context);

    CHECK(unexpected_results == 0);
    CHECK(bad_samples.load() == 0);
    CHECK(all_ended);
    CHECK(destroyed);
    CHECK(host.streams.total_reads() > 0);
    CHECK(host.streams.open_streams() == 0);
    CHECK(host.streams.errors() == 0);
    CHECK(host.allocator.live_allocations() == 0);
}

} // namespace

TEST_CASE("thread stress: streams play, loop and stop while a third thread completes reads") {
    check_stream_threads(rakit::test::golden_bytes("input_vorbis_sweep_mono.ogg"));
}

TEST_CASE("thread stress: MP3 streams play, loop and stop while a third thread completes reads") {
    check_stream_threads(rakit::test::golden_bytes("input_mp3_long_cbr.mp3"));
    // The first plays of a loop count the frames of the file.
    check_stream_threads(rakit::test::golden_bytes("input_mp3_long_vbr.mp3"));
}

// The last instance of a file releases it, while the audio thread renders.
TEST_CASE("thread stress: files by path play, share and go while a third thread completes reads") {
    TestHost host;
    std::vector<std::string> paths;
    for (const std::string_view name :
         {"input_vorbis_sweep_mono.ogg", "input_tone_16bit_mono.wav", "input_mp3_long_vbr.mp3"}) {
        const std::string bytes = rakit::test::golden_bytes(name);
        // A build without the MP3 decoder does not play the last one.
        if (name.ends_with(".mp3") && (rkau_get_build_options() & RKAU_BUILD_OPTION_MP3) == 0) {
            continue;
        }
        REQUIRE(!bytes.empty());
        host.files.add(std::string(name), bytes);
        host.streams.add(std::string(name), bytes);
        paths.emplace_back(name);
    }
    host.streams.set_mode(MemoryStreams::Mode::threaded);
    rkau_context_desc desc = host.context_desc();
    desc.max_streams = 4;
    desc.max_voices = 6;
    desc.max_instances = 12;
    desc.max_decoders = 3;
    desc.max_commands = 8;
    desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    rkau_context* context = nullptr;
    REQUIRE(rkau_context_create(&desc, &context) == RKAU_OK);

    std::atomic<bool> stop{false};
    std::atomic<std::size_t> bad_samples{0};
    std::atomic<std::size_t> blocks{0};
    std::thread audio(render_until, context, std::cref(stop), std::ref(bad_samples),
                      std::ref(blocks));
    std::vector<rkau_instance> recent(8);
    const std::size_t unexpected_results = play_and_stop_files(context, paths, blocks, recent);
    CHECK(rkau_bus_stop_all(context, 1, 0.0F) == RKAU_OK);
    const bool all_ended = wait_for_no_instance(context);
    // Each file went back to the host.
    CHECK(host.files.live_files() == 0);
    stop.store(true, std::memory_order_release);
    audio.join();
    const bool destroyed = destroy_when_reads_are_done(context);

    CHECK(unexpected_results == 0);
    CHECK(bad_samples.load() == 0);
    CHECK(all_ended);
    CHECK(destroyed);
    CHECK(host.streams.total_reads() > 0);
    CHECK(host.streams.open_streams() == 0);
    CHECK(host.streams.errors() + host.files.errors() + host.allocator.errors() == 0);
    CHECK(host.allocator.live_allocations() == 0);
}

TEST_CASE("thread stress: music starts, changes and stops while a third thread completes reads") {
    TestHost host;
    const std::string sweep = rakit::test::golden_bytes("input_vorbis_sweep_mono.ogg");
    REQUIRE(!sweep.empty());
    host.files.add("events.toml", music_file("0"));
    host.files.add("music.ogg", sweep);
    host.streams.add("music.ogg", sweep);
    host.streams.set_mode(MemoryStreams::Mode::threaded);
    rkau_context_desc desc = host.context_desc();
    // Room for two sections, and a queue that is often full.
    desc.max_streams = 6;
    desc.max_voices = 7;
    desc.max_instances = 12;
    desc.max_decoders = 4;
    desc.max_commands = 4;
    desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    desc.clock = rkau_clock{.user_data = nullptr, .now = &steady_nanoseconds};
    rkau_context* context = nullptr;
    REQUIRE(rkau_context_create(&desc, &context) == RKAU_OK);
    REQUIRE(rkau_event_file_load(context, "events.toml", 11) == RKAU_OK);
    std::vector<rkau_music_id> pieces;
    for (const std::string_view name : {"stream", "compressed", "decoded"}) {
        rkau_music_id music = 0;
        CHECK(rkau_music_find(context, name.data(), name.size(), &music) == RKAU_OK);
        pieces.push_back(music);
    }
    const std::vector<rkau_event_id> events = find_events(context, {"beep"});

    std::atomic<bool> stop{false};
    std::atomic<std::size_t> bad_samples{0};
    std::atomic<std::size_t> blocks{0};
    std::thread audio(render_until, context, std::cref(stop), std::ref(bad_samples),
                      std::ref(blocks));
    const std::size_t unexpected_results =
        play_and_stop_music(host, context, pieces, events[0], blocks);
    const bool all_ended = wait_for_no_instance(context);
    stop.store(true, std::memory_order_release);
    audio.join();
    const bool destroyed = destroy_when_reads_are_done(context);

    CHECK(unexpected_results == 0);
    CHECK(bad_samples.load() == 0);
    CHECK(all_ended);
    CHECK(destroyed);
    CHECK(host.streams.total_reads() > 0);
    CHECK(host.streams.open_streams() == 0);
    CHECK(host.streams.errors() == 0);
    CHECK(host.allocator.live_allocations() == 0);
}

// The audio thread renders at the pace of a device, the game thread updates
// at its own pace, and the host completes reads on its own thread.
TEST_CASE("streamed music at normal timing has no underrun") {
    TestHost host;
    const std::string music = rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg");
    REQUIRE(!music.empty());
    host.files.add("events.toml", "[events.music]\nsounds = ['music.ogg']\nload = 'stream'\n"
                                  "loop = true\n");
    host.streams.add("music.ogg", music);
    host.streams.set_mode(MemoryStreams::Mode::threaded);
    const rkau_context_desc desc = host.context_desc();
    rkau_context* context = nullptr;
    REQUIRE(rkau_context_create(&desc, &context) == RKAU_OK);
    REQUIRE(rkau_event_file_load(context, "events.toml", 11) == RKAU_OK);
    rkau_event_id music_event = 0;
    REQUIRE(rkau_event_find(context, "music", 5, &music_event) == RKAU_OK);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context, music_event, &instance) == RKAU_OK);
    // The music starts when its first block is read.
    for (int round = 0; round < 5000 && host.streams.total_reads() == 0; ++round) {
        rkau_context_update(context, 0.0F);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    std::atomic<bool> stop{false};
    std::atomic<std::size_t> loud_blocks{0};
    // 1.5 seconds of audio: six loops of the file.
    std::thread audio(render_at_device_pace, context, 281, std::ref(loud_blocks), std::ref(stop));
    while (!stop.load(std::memory_order_acquire)) {
        rkau_context_update(context, 1.0F / 60.0F);
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }
    audio.join();

    rkau_debug_counters counters{};
    counters.struct_size = sizeof(counters);
    CHECK(rkau_debug_get_counters(context, &counters) == RKAU_OK);
    CHECK(counters.stream_underruns == 0);
    CHECK(loud_blocks.load() > 200);
    rkau_instance_stop(context, instance, 0.0F);
    CHECK(destroy_when_reads_are_done(context));
    CHECK(host.streams.open_streams() == 0);
    CHECK(host.allocator.live_allocations() == 0);
}

namespace {

// The game thread of the voice choice test: plays the two events in turns, stops
// some instances and updates, for at least 4000 steps and until the audio
// thread rendered 2000 blocks. Keeps each handle in `played`. Gives the
// count of results that are not allowed.
std::size_t play_low_and_high(rkau_context* context, rkau_event_id low, rkau_event_id high,
                              const std::atomic<std::size_t>& blocks,
                              std::vector<rkau_instance>& played) {
    std::size_t unexpected_results = 0;
    for (std::size_t step = 0; step < 4000 || blocks.load(std::memory_order_relaxed) < 2000;
         ++step) {
        rkau_instance instance = 0;
        const rkau_result result = rkau_event_play(context, step % 3 == 0 ? high : low, &instance);
        if (result == RKAU_OK) {
            played.push_back(instance);
        } else if (result != RKAU_ERROR_POOL_FULL && result != RKAU_ERROR_INSTANCE_LIMIT) {
            ++unexpected_results;
        }
        if (step % 5 == 0 && !played.empty()) {
            rkau_instance_stop(context, played[(step * 7) % played.size()], RKAU_FADE_EVENT);
        }
        if (rkau_context_update(context, 1.0F / 240.0F) != RKAU_OK) {
            ++unexpected_results;
        }
        if (step % 64 == 0) {
            std::this_thread::yield();
        }
    }
    return unexpected_results;
}

// The handles of `played` that did not get exactly one ended notification.
std::size_t wrong_notifications(const std::map<rkau_instance, int>& ended,
                                const std::vector<rkau_instance>& played) {
    std::size_t wrong = 0;
    for (const rkau_instance instance : played) {
        const auto found = ended.find(instance);
        if (found == ended.end() || found->second != 1) {
            ++wrong;
        }
    }
    return wrong;
}

// Counts the ended notifications of each handle.
void count_ended(void* user_data, const rkau_notification* notification) {
    auto& ended = *static_cast<std::map<rkau_instance, int>*>(user_data);
    ++ended[notification->instance];
}

} // namespace

TEST_CASE("thread stress: virtual voices, instance limits and notifications while rendering") {
    TestHost host;
    const std::optional<std::string> tone = rakit::test::read_file_bytes(
        std::string(RAKIT_AUDIO_GOLDEN_DIR) + "/input_tone_16bit_mono.wav");
    const std::optional<std::string> cd_tone = rakit::test::read_file_bytes(
        std::string(RAKIT_AUDIO_GOLDEN_DIR) + "/input_tone_44k_float_mono.wav");
    REQUIRE(tone.has_value());
    REQUIRE(cd_tone.has_value());
    host.files.add("events.toml", "[events.low]\n"
                                  "sounds = ['tone.wav', 'cd.wav']\n"
                                  "priority = 0\nmax_instances = 3\nat_limit = 'stop_quietest'\n"
                                  "volume_db = [-12, 0]\npitch_semitones = [-5, 5]\n"
                                  "fade_in = 0.001\nfade_out = 0.002\nloop = true\n"
                                  "[events.high]\n"
                                  "sounds = ['cd.wav']\npick = 'random_no_repeat'\n"
                                  "priority = 255\nmax_instances = 2\nat_limit = 'stop_oldest'\n"
                                  "fade_out = 0.001\n");
    host.files.add("tone.wav", *tone);
    host.files.add("cd.wav", *cd_tone);
    std::map<rkau_instance, int> ended;
    rkau_context_desc desc = host.context_desc();
    desc.max_voices = 4;
    desc.max_instances = 16;
    desc.max_commands = 8;
    desc.notifications = rkau_notification_callback{.user_data = &ended, .notify = &count_ended};
    rkau_context* context = nullptr;
    REQUIRE(rkau_context_create(&desc, &context) == RKAU_OK);
    REQUIRE(rkau_event_file_load(context, "events.toml", 11) == RKAU_OK);
    rkau_event_id low = 0;
    rkau_event_id high = 0;
    REQUIRE(rkau_event_find(context, "low", 3, &low) == RKAU_OK);
    REQUIRE(rkau_event_find(context, "high", 4, &high) == RKAU_OK);

    std::atomic<bool> stop{false};
    std::atomic<std::size_t> bad_samples{0};
    std::atomic<std::size_t> blocks{0};
    std::thread audio(render_until, context, std::cref(stop), std::ref(bad_samples),
                      std::ref(blocks));

    std::vector<rkau_instance> played;
    const std::size_t unexpected_results = play_low_and_high(context, low, high, blocks, played);
    const bool all_ended = stop_and_wait(context, played);
    stop.store(true, std::memory_order_release);
    audio.join();

    CHECK(unexpected_results == 0);
    CHECK(bad_samples.load() == 0);
    CHECK(all_ended);
    // Each instance gave exactly one ended notification.
    CHECK(wrong_notifications(ended, played) == 0);
    CHECK(ended.size() == played.size());
    rkau_context_destroy(context);
    CHECK(host.allocator.live_allocations() == 0);
}

namespace {

// Loads mix.toml and finds its buses. Gives the count of results that are
// not allowed.
std::size_t load_mix(rkau_context* context, std::vector<rkau_bus_id>& buses) {
    std::size_t unexpected_results = 0;
    if (rkau_mix_load(context, "mix.toml", 8) != RKAU_OK) {
        ++unexpected_results;
    }
    for (const std::string_view name : {"game", "steps", "music"}) {
        rkau_bus_id bus = 0;
        if (rkau_bus_find(context, name.data(), name.size(), &bus) != RKAU_OK) {
            ++unexpected_results;
        }
        buses.push_back(bus);
    }
    return unexpected_results;
}

// Changes the playback in step `step` of the mix test: the player volumes and
// the stop of a bus, the mono output, and the pause of `played`, the instance
// of this step, or the resume of the ones in `paused`. Gives the count of
// results that are not allowed.
std::size_t control_playback(rkau_context* context, std::size_t step, rkau_instance played,
                             const std::vector<rkau_bus_id>& buses,
                             std::vector<rkau_instance>& paused) {
    std::size_t unexpected_results = 0;
    const rkau_bus_id bus = buses[step % buses.size()];
    const float volume = static_cast<float>(step % 5) / 4.0F;
    if (step % 3 == 0 && rkau_bus_set_volume(context, bus, volume) != RKAU_OK) {
        ++unexpected_results;
    }
    if (step % 7 == 0 && rkau_context_set_mono(context, step % 2) != RKAU_OK) {
        ++unexpected_results;
    }
    if (step % 97 == 0 &&
        rkau_bus_stop_all(context, bus, step % 2 == 0 ? 0.01F : RKAU_FADE_EVENT) != RKAU_OK) {
        ++unexpected_results;
    }
    if (played != 0 && step % 5 == 0) {
        paused.push_back(played);
        if (rkau_instance_set_paused(context, played, 1) != RKAU_OK) {
            ++unexpected_results;
        }
    }
    if (paused.size() >= 8) {
        for (const rkau_instance instance : paused) {
            const rkau_result resumed = rkau_instance_set_paused(context, instance, 0);
            // A stop of its bus ended it.
            if (resumed != RKAU_OK && resumed != RKAU_ERROR_STALE_HANDLE) {
                ++unexpected_results;
            }
        }
        paused.clear();
    }
    return unexpected_results;
}

// Finds the events e0, e1 and so on. Gives the count of results that are not
// allowed.
std::size_t find_events(rkau_context* context, std::vector<rkau_event_id>& events) {
    std::size_t unexpected_results = 0;
    for (std::size_t index = 0; index < events.size(); ++index) {
        const std::string name = "e" + std::to_string(index);
        if (rkau_event_find(context, name.data(), name.size(), &events[index]) != RKAU_OK) {
            ++unexpected_results;
        }
    }
    return unexpected_results;
}

// The game thread of the mix test: loads the mix in the middle, plays on
// three buses, pauses and resumes them, changes the playback of the buses and
// the instances, turns two snapshots on and off, and updates, for at least
// 4000 steps and until the audio thread rendered 2000 blocks. Gives the count
// of results that are not allowed.
std::size_t play_and_pause(rkau_context* context, const std::atomic<std::size_t>& blocks) {
    std::size_t unexpected_results = 0;
    std::vector<rkau_event_id> events(3);
    unexpected_results += find_events(context, events);
    std::vector<rkau_bus_id> buses;
    std::vector<rkau_instance> paused;
    for (std::size_t step = 0; step < 4000 || blocks.load(std::memory_order_relaxed) < 2000;
         ++step) {
        if (step == 500) {
            unexpected_results += load_mix(context, buses);
        }
        rkau_instance instance = 0;
        const rkau_result played = rkau_event_play(context, events[step % 3], &instance);
        if (played != RKAU_OK && played != RKAU_ERROR_POOL_FULL) {
            ++unexpected_results;
        }
        if (!buses.empty() && step % 7 == 0) {
            const rkau_bus_id bus = buses[(step / 7) % buses.size()];
            if (rkau_bus_set_paused(context, bus, static_cast<std::uint32_t>((step / 3) % 2)) !=
                RKAU_OK) {
                ++unexpected_results;
            }
        }
        if (!buses.empty()) {
            unexpected_results += control_playback(context, step, instance, buses, paused);
        }
        // Ids 1 and 2: the mix has two snapshots.
        if (!buses.empty() && step % 11 == 0 &&
            rkau_snapshot_set_active(context, static_cast<rkau_snapshot_id>(1 + (step % 2)),
                                     static_cast<std::uint32_t>((step / 5) % 2)) != RKAU_OK) {
            ++unexpected_results;
        }
        if (rkau_context_update(context, 1.0F / 120.0F) != RKAU_OK) {
            ++unexpected_results;
        }
        if (step % 64 == 0) {
            std::this_thread::yield();
        }
    }
    // Resume all, so that each instance can end.
    for (const rkau_bus_id bus : buses) {
        rkau_bus_set_paused(context, bus, 0);
    }
    for (const rkau_instance instance : paused) {
        rkau_instance_set_paused(context, instance, 0);
    }
    rkau_context_update(context, 0.0F);
    return unexpected_results;
}

// Updates until all 32 instances of the mix test are free again: the sounds
// are short. Gives false when they are not free in time.
bool wait_until_instances_free(rkau_context* context) {
    bool all_ended = false;
    for (int round = 0; round < 30000 && !all_ended; ++round) {
        rkau_context_update(context, 0.0F);
        rkau_instance instance = 0;
        rkau_event_id event = 0;
        rkau_event_find(context, "e0", 2, &event);
        std::vector<rkau_instance> probes;
        while (rkau_event_play(context, event, &instance) == RKAU_OK) {
            probes.push_back(instance);
        }
        all_ended = probes.size() == 32;
        for (const rkau_instance probe : probes) {
            rkau_instance_stop(context, probe, 0.0F);
        }
        rkau_context_update(context, 0.0F);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return all_ended;
}

} // namespace

TEST_CASE("thread stress: a mix load, bus pauses and plays on buses while rendering") {
    TestHost host;
    const std::optional<std::string> tone = rakit::test::read_file_bytes(
        std::string(RAKIT_AUDIO_GOLDEN_DIR) + "/input_tone_16bit_mono.wav");
    REQUIRE(tone.has_value());
    const std::optional<std::string> vorbis = rakit::test::read_file_bytes(
        std::string(RAKIT_AUDIO_GOLDEN_DIR) + "/input_vorbis_tone_mono.ogg");
    REQUIRE(vorbis.has_value());
    // A decoded WAV file, a compressed Vorbis file and a Vorbis stream, whose
    // reads a third thread completes.
    host.files.add("events.toml", "[events.e0]\nsounds = ['tone.wav']\nbus = 'steps'\n"
                                  "[events.e1]\nsounds = ['tone.ogg']\nbus = 'music'\n"
                                  "[events.e2]\nsounds = ['tone.ogg']\nload = 'stream'\n"
                                  "bus = 'game'\n");
    host.files.add("tone.ogg", *vorbis);
    host.streams.add("tone.ogg", *vorbis);
    host.streams.set_mode(MemoryStreams::Mode::threaded);
    host.files.add("mix.toml", "[bus.game]\nhigh_pass_hz = 100\n"
                               "[bus.steps]\nparent = 'game'\nlow_pass_hz = 2000\n"
                               "[bus.music]\nvolume_db = -6\n"
                               "[bus.steps.sends]\nhall = -6\n[bus.music.sends]\nhall = -12\n"
                               "[bus.hall.reverb]\ndecay_seconds = 0.5\n"
                               "[bus.master.limiter]\nceiling_db = -3\n"
                               "[[ducking]]\nwhen = 'game'\ntarget = 'music'\namount_db = 12\n"
                               "attack_ms = 20\nrelease_ms = 20\n"
                               "[snapshot.pause]\nfade_ms = 50\n[snapshot.pause.bus.game]\n"
                               "volume_db = -20\nlow_pass_hz = 500\n"
                               "[snapshot.water]\nfade_ms = 80\npriority = 1\n"
                               "[snapshot.water.bus.steps]\nlow_pass_hz = 300\n"
                               "[snapshot.water.bus.hall.reverb]\ndecay_seconds = 2\n");
    host.files.add("tone.wav", *tone);
    rkau_context_desc desc = host.context_desc();
    desc.max_voices = 16;
    desc.max_instances = 32;
    // Fewer than the Vorbis sounds that play, so that they change hands.
    desc.max_decoders = 4;
    desc.max_commands = 8;
    rkau_context* context = nullptr;
    REQUIRE(rkau_context_create(&desc, &context) == RKAU_OK);
    REQUIRE(rkau_event_file_load(context, "events.toml", 11) == RKAU_OK);

    std::atomic<bool> stop{false};
    std::atomic<std::size_t> bad_samples{0};
    std::atomic<std::size_t> blocks{0};
    std::thread audio(render_until, context, std::cref(stop), std::ref(bad_samples),
                      std::ref(blocks));
    const std::size_t unexpected_results = play_and_pause(context, blocks);
    const bool all_ended = wait_until_instances_free(context);
    stop.store(true, std::memory_order_release);
    audio.join();
    // The streams close when their last reads are complete.
    for (int round = 0; round < 30000 && host.streams.open_streams() > 0; ++round) {
        rkau_context_update(context, 0.0F);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    CHECK(unexpected_results == 0);
    CHECK(bad_samples.load() == 0);
    CHECK(all_ended);
    CHECK(rkau_context_destroy(context) == RKAU_OK);
    CHECK(host.allocator.live_allocations() == 0);
    CHECK(host.streams.errors() == 0);
}

namespace {

// The files that the reload test changes, each one with the texts that it
// gets in turns. Some of them are broken.
struct ChangedFile {
    std::string path;
    std::vector<std::string> texts;
};

std::vector<ChangedFile> changed_files(const std::string& tone, const std::string& vorbis) {
    const std::string start = "[events.e0]\nsounds = ['tone.wav']\nloop = true\n";
    return {
        ChangedFile{
            .path = "mix.toml",
            .texts =
                {
                    "[bus.game]\n[bus.steps]\nparent = 'game'\nlow_pass_hz = 2000\n"
                    "[bus.music]\n[bus.steps.sends]\nhall = -6\n"
                    "[bus.hall.reverb]\ndecay_seconds = 0.5\n"
                    "[bus.master.limiter]\nceiling_db = -3\n"
                    "[snapshot.pause]\nbus.game.volume_db = -20\n",
                    // The same way through the buses, with other values.
                    "[bus.music]\nvolume_db = -6\n[bus.game]\nhigh_pass_hz = 100\n"
                    "[bus.steps]\nparent = 'game'\n[bus.steps.sends]\nhall = -12\n"
                    "[bus.hall.reverb]\ndecay_seconds = 2\n"
                    "[bus.master.limiter]\nceiling_db = -6\n"
                    "[[ducking]]\nwhen = 'game'\ntarget = 'music'\namount_db = 12\n"
                    "[snapshot.pause]\nbus.game.low_pass_hz = 300\n",
                    "[bus.game]\nvolume_db = 'broken'\n",
                    // Buses that are gone.
                    "[bus.music]\n",
                },
        },
        ChangedFile{
            .path = "events.toml",
            .texts =
                {
                    start + "bus = 'steps'\n[events.e1]\nsounds = ['tone.ogg']\n"
                            "bus = 'music'\nvolume_db = [-6, 0]\n"
                            "[events.e2]\nsounds = ['tone.ogg']\nload = 'stream'\n"
                            "bus = 'game'\n",
                    start + "bus = 'game'\npitch_semitones = 3\n"
                            "[events.e2]\nsounds = ['tone.wav']\n",
                    start + "volume_db = \n",
                },
        },
        ChangedFile{.path = "tone.wav", .texts = {tone, "not a sound file", tone}},
        ChangedFile{.path = "tone.ogg", .texts = {vorbis, tone}},
    };
}

// The game thread of the reload test: plays three events, stops some
// instances, pauses a bus, and changes a file every few steps, until it made
// 400 changes and the audio thread rendered 2000 blocks. Gives the count of
// results that are not allowed.
std::size_t play_and_reload(TestHost& host, rkau_context* context,
                            const std::vector<ChangedFile>& files,
                            const std::atomic<std::size_t>& blocks) {
    std::size_t unexpected_results = 0;
    const auto expect = [&](bool allowed) { unexpected_results += allowed ? 0U : 1U; };
    std::vector<rkau_event_id> events(3);
    for (std::size_t index = 0; index < events.size(); ++index) {
        const std::string name = "e" + std::to_string(index);
        expect(rkau_event_find(context, name.data(), name.size(), &events[index]) == RKAU_OK);
    }
    rkau_bus_id game = 0;
    expect(rkau_bus_find(context, "game", 4, &game) == RKAU_OK);
    std::vector<rkau_instance> recent(8);
    std::size_t changes = 0;
    for (std::size_t step = 0; changes < 400 || blocks.load(std::memory_order_relaxed) < 2000;
         ++step) {
        rkau_instance& place = recent[step % recent.size()];
        const rkau_result stopped = rkau_instance_stop(context, place, 0.001F);
        expect(place == 0 || stopped == RKAU_OK || stopped == RKAU_ERROR_STALE_HANDLE);
        place = 0;
        const rkau_result played = rkau_event_play(context, events[step % 3], &place);
        expect(played == RKAU_OK || played == RKAU_ERROR_POOL_FULL);
        expect(rkau_bus_set_paused(context, game, (step / 16) % 4 == 0 ? 1 : 0) == RKAU_OK);
        expect(rkau_snapshot_set_active(context, 1, (step / 32) % 2 == 0 ? 1 : 0) == RKAU_OK);
        if (step % 5 == 0) {
            const ChangedFile& file = files[changes % files.size()];
            host.files.add(file.path, file.texts[(changes / files.size()) % file.texts.size()]);
            const rkau_result changed =
                rkau_file_changed(context, file.path.data(), file.path.size());
            expect(changed == RKAU_OK || changed == RKAU_ERROR_INVALID_FILE);
            ++changes;
        }
        expect(rkau_context_update(context, 1.0F / 120.0F) == RKAU_OK);
        if (step % 64 == 0) {
            std::this_thread::yield();
        }
    }
    expect(rkau_bus_set_paused(context, game, 0) == RKAU_OK);
    expect(stop_and_wait(context, recent));
    return unexpected_results;
}

} // namespace

TEST_CASE("thread stress: changed event, mix and sound files while rendering") {
    TestHost host;
    const std::optional<std::string> tone = rakit::test::read_file_bytes(
        std::string(RAKIT_AUDIO_GOLDEN_DIR) + "/input_tone_16bit_mono.wav");
    REQUIRE(tone.has_value());
    const std::optional<std::string> vorbis = rakit::test::read_file_bytes(
        std::string(RAKIT_AUDIO_GOLDEN_DIR) + "/input_vorbis_tone_mono.ogg");
    REQUIRE(vorbis.has_value());
    const std::vector<ChangedFile> files = changed_files(*tone, *vorbis);
    for (const ChangedFile& file : files) {
        host.files.add(file.path, file.texts.front());
    }
    host.streams.add("tone.ogg", *vorbis);
    host.streams.set_mode(MemoryStreams::Mode::threaded);
    rkau_context_desc desc = host.context_desc();
    desc.max_voices = 16;
    desc.max_instances = 32;
    desc.max_decoders = 4;
    desc.max_commands = 8;
    rkau_context* context = nullptr;
    REQUIRE(rkau_context_create(&desc, &context) == RKAU_OK);
    REQUIRE(rkau_mix_load(context, "mix.toml", 8) == RKAU_OK);
    REQUIRE(rkau_event_file_load(context, "events.toml", 11) == RKAU_OK);

    std::atomic<bool> stop{false};
    std::atomic<std::size_t> bad_samples{0};
    std::atomic<std::size_t> blocks{0};
    std::thread audio(render_until, context, std::cref(stop), std::ref(bad_samples),
                      std::ref(blocks));
    const std::size_t unexpected_results = play_and_reload(host, context, files, blocks);
    stop.store(true, std::memory_order_release);
    audio.join();
    for (int round = 0; round < 30000 && host.streams.open_streams() > 0; ++round) {
        rkau_context_update(context, 0.0F);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    CHECK(unexpected_results == 0);
    CHECK(bad_samples.load() == 0);
    CHECK(rkau_context_destroy(context) == RKAU_OK);
    CHECK(host.allocator.live_allocations() == 0);
    CHECK(host.files.live_files() == 0);
    CHECK(host.streams.errors() == 0);
}

namespace {

// A mono 16-bit WAV file of 4000 frames with cue points at 0, 1000, 2000
// and 3999 after its samples, with names.
std::string wav_with_markers() {
    std::string bytes =
        rakit::test::make_wav(rakit::test::WavSpec(), std::vector<double>(4000, 0.25));
    std::string cue;
    rakit::test::append_u32(cue, 4);
    std::string labels = "adtl";
    std::uint32_t cue_id = 1;
    for (const std::uint32_t position : {0U, 1000U, 2000U, 3999U}) {
        rakit::test::append_u32(cue, cue_id);
        rakit::test::append_u32(cue, position);
        cue += "data";
        rakit::test::append_u32(cue, 0);
        rakit::test::append_u32(cue, 0);
        rakit::test::append_u32(cue, position);
        std::string label;
        rakit::test::append_u32(label, cue_id);
        label += 'm';
        label += '\0';
        labels += "labl";
        rakit::test::append_u32(labels, static_cast<std::uint32_t>(label.size()));
        labels += label;
        ++cue_id;
    }
    bytes += "cue ";
    rakit::test::append_u32(bytes, static_cast<std::uint32_t>(cue.size()));
    bytes += cue;
    bytes += "LIST";
    rakit::test::append_u32(bytes, static_cast<std::uint32_t>(labels.size()));
    bytes += labels;
    rakit::test::set_riff_size(bytes);
    return bytes;
}

// Checks the notifications on the game thread: the markers of each
// instance come before its ended notification, with valid names.
struct MarkerOrder {
    std::map<rkau_instance, bool> ended;
    std::size_t markers = 0;
    std::size_t errors = 0;

    static void notify(void* user_data, const rkau_notification* notification) {
        auto& self = *static_cast<MarkerOrder*>(user_data);
        if (notification->type == RKAU_NOTIFICATION_ENDED) {
            if (self.ended[notification->instance]) {
                ++self.errors;
            }
            self.ended[notification->instance] = true;
            return;
        }
        ++self.markers;
        if (self.ended[notification->instance] || notification->marker_name_length != 1 ||
            notification->marker_name[0] != 'm' || notification->marker_name[1] != '\0') {
            ++self.errors;
        }
    }
};

} // namespace

TEST_CASE("thread stress: markers of memory and stream sounds while rendering and reading") {
    TestHost host;
    const std::string wav = wav_with_markers();
    host.files.add("events.toml", "[events.once]\nsounds = ['line.wav']\nload = 'stream'\n"
                                  "[events.loop]\nsounds = ['line.wav']\nloop = true\n"
                                  "pitch_semitones = [-5, 5]\n");
    host.files.add("line.wav", wav);
    host.streams.add("line.wav", wav);
    host.streams.set_mode(MemoryStreams::Mode::threaded);
    MarkerOrder order;
    rkau_context_desc desc = host.context_desc();
    desc.max_streams = 4;
    desc.max_voices = 8;
    desc.max_instances = 16;
    desc.max_commands = 8;
    // A small queue, so that it is full at times.
    desc.max_markers = 16;
    desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    desc.notifications =
        rkau_notification_callback{.user_data = &order, .notify = &MarkerOrder::notify};
    rkau_context* context = nullptr;
    REQUIRE(rkau_context_create(&desc, &context) == RKAU_OK);
    REQUIRE(rkau_event_file_load(context, "events.toml", 11) == RKAU_OK);
    const std::vector<rkau_event_id> events = find_events(context, {"once", "loop"});

    std::atomic<bool> stop{false};
    std::atomic<std::size_t> bad_samples{0};
    std::atomic<std::size_t> blocks{0};
    std::thread audio(render_until, context, std::cref(stop), std::ref(bad_samples),
                      std::ref(blocks));
    std::vector<rkau_instance> recent(4);
    const std::size_t unexpected_results = play_and_stop_streams(context, events, blocks, recent);
    const bool all_ended = stop_and_wait(context, recent);
    stop.store(true, std::memory_order_release);
    audio.join();
    const bool destroyed = destroy_when_reads_are_done(context);

    CHECK(unexpected_results == 0);
    CHECK(bad_samples.load() == 0);
    CHECK(all_ended);
    CHECK(destroyed);
    CHECK(order.markers > 0);
    CHECK(order.errors == 0);
    CHECK(host.streams.errors() == 0);
    CHECK(host.allocator.live_allocations() == 0);
}

TEST_CASE("thread stress: game parameters move curves and filters while rendering") {
    TestHost host;
    const std::optional<std::string> tone = rakit::test::read_file_bytes(
        std::string(RAKIT_AUDIO_GOLDEN_DIR) + "/input_tone_16bit_mono.wav");
    REQUIRE(tone.has_value());
    host.files.add("tone.wav", *tone);
    host.files.add("events.toml",
                   "[events.engine]\nsounds = ['tone.wav']\nloop = true\npriority = 64\n"
                   "params.speed = { range = [0, 1], smoothing = 0.1 }\n"
                   "params.load = { range = [0, 1] }\n"
                   "[[events.engine.curves]]\nparam = 'speed'\ntarget = 'volume_db'\n"
                   "points = [[0, -24], [1, 0]]\n"
                   "[[events.engine.curves]]\nparam = 'speed'\ntarget = 'pitch_semitones'\n"
                   "points = [[0, -12], [1, 12]]\n"
                   "[[events.engine.curves]]\nparam = 'load'\ntarget = 'low_pass_hz'\n"
                   "points = [[0, 200], [1, 20000]]\n"
                   "[[events.engine.curves]]\nparam = 'load'\ntarget = 'high_pass_hz'\n"
                   "points = [[0, 10], [1, 2000]]\n");
    rkau_context_desc desc = host.context_desc();
    desc.max_voices = 8;
    desc.max_instances = 16;
    desc.max_commands = 8;
    rkau_context* context = nullptr;
    REQUIRE(rkau_context_create(&desc, &context) == RKAU_OK);
    REQUIRE(rkau_event_file_load(context, "events.toml", 11) == RKAU_OK);
    rkau_event_id event = 0;
    rkau_param_id speed = 0;
    rkau_param_id load = 0;
    REQUIRE(rkau_event_find(context, "engine", 6, &event) == RKAU_OK);
    REQUIRE(rkau_param_find(context, "speed", 5, &speed) == RKAU_OK);
    REQUIRE(rkau_param_find(context, "load", 4, &load) == RKAU_OK);

    std::atomic<bool> stop{false};
    std::atomic<std::size_t> bad_samples{0};
    std::atomic<std::size_t> blocks{0};
    std::thread audio(render_until, context, std::cref(stop), std::ref(bad_samples),
                      std::ref(blocks));

    std::vector<rkau_instance> recent(8);
    const std::size_t unexpected_results =
        play_and_set_params(context, event, {speed, load}, blocks, recent);
    const bool all_ended = stop_and_wait(context, recent);
    stop.store(true, std::memory_order_release);
    audio.join();

    CHECK(unexpected_results == 0);
    CHECK(bad_samples.load() == 0);
    CHECK(all_ended);
    rkau_context_destroy(context);
    CHECK(host.allocator.live_allocations() == 0);
}

namespace {

// Reads all debug data of `context` on the game thread. Gives the count of
// results that are not allowed.
// The results of the game thread of the debug data stress test.
struct DebugRun {
    std::size_t unexpected_results = 0;
    // The allocations during the reads of the debug data.
    std::size_t read_allocations = 0;
    // Reads that got values that the audio thread wrote: a bus level above
    // 0, and a voice with a play position.
    std::size_t sounding_levels = 0;
    std::size_t moving_voices = 0;
};

// Reads all debug data once, and adds what it got to `run`.
void read_debug_data(const rkau_context* context, rkau_bus_id music,
                     std::vector<rkau_debug_voice>& rows, DebugRun& run) {
    std::size_t unexpected_results = 0;
    rkau_debug_render_times times{};
    times.struct_size = sizeof(times);
    unexpected_results += rkau_debug_get_render_times(context, &times) == RKAU_OK ? 0U : 1U;
    rkau_debug_bus_levels levels{};
    levels.struct_size = sizeof(levels);
    unexpected_results += rkau_debug_get_bus_levels(context, music, &levels) == RKAU_OK ? 0U : 1U;
    unexpected_results += levels.peak[0] >= 0.0F && levels.peak[0] < 2.0F ? 0U : 1U;
    run.sounding_levels += levels.peak[0] > 0.0F ? 1U : 0U;
    rows[0].struct_size = sizeof(rkau_debug_voice);
    std::uint32_t count = 0;
    unexpected_results +=
        rkau_debug_get_voices(context, rows.data(), static_cast<std::uint32_t>(rows.size()),
                              &count) == RKAU_OK
            ? 0U
            : 1U;
    const std::span<const rkau_debug_voice> listed =
        std::span(rows).first(std::min<std::size_t>(count, rows.size()));
    run.moving_voices += static_cast<std::size_t>(std::ranges::count_if(
        listed, [](const rkau_debug_voice& row) { return row.play_seconds > 0.0; }));
    rkau_debug_counters counters{};
    counters.struct_size = sizeof(counters);
    unexpected_results += rkau_debug_get_counters(context, &counters) == RKAU_OK ? 0U : 1U;
    rkau_debug_pool_use pool{};
    pool.struct_size = sizeof(pool);
    unexpected_results +=
        rkau_debug_get_pool(context, RKAU_DEBUG_POOL_VOICES, &pool) == RKAU_OK ? 0U : 1U;
    rkau_debug_memory memory{};
    memory.struct_size = sizeof(memory);
    unexpected_results +=
        rkau_debug_get_memory(context, RKAU_MEMORY_TAG_POOL, &memory) == RKAU_OK ? 0U : 1U;
    run.unexpected_results += unexpected_results;
}

// The game thread of the debug data stress test: plays `event`, loads the
// mix once, updates, and reads all debug data after each update, until the
// audio thread rendered enough blocks.
DebugRun play_and_read_debug(rkau_context* context, rkau_event_id event,
                             const std::atomic<std::size_t>& blocks,
                             const rakit::test::CountingAllocator& allocator) {
    DebugRun run;
    std::size_t& unexpected_results = run.unexpected_results;
    std::vector<rkau_debug_voice> rows(16);
    rkau_bus_id music = 1;
    for (std::size_t step = 0; step < 3000 || blocks.load(std::memory_order_relaxed) < 1500;
         ++step) {
        if (step == 500) {
            // The bus indexes change while the levels are on.
            unexpected_results += rkau_mix_load(context, "mix.toml", 8) == RKAU_OK ? 0U : 1U;
            unexpected_results += rkau_bus_find(context, "music", 5, &music) == RKAU_OK ? 0U : 1U;
        }
        if (step % 4 == 0) {
            rkau_instance instance = 0;
            const rkau_result played = rkau_event_play(context, event, &instance);
            unexpected_results += played == RKAU_OK || played == RKAU_ERROR_POOL_FULL ? 0U : 1U;
        }
        unexpected_results += rkau_context_update(context, 1.0F / 60.0F) == RKAU_OK ? 0U : 1U;
        const std::size_t allocations = allocator.total_allocations();
        read_debug_data(context, music, rows, run);
        run.read_allocations += allocator.total_allocations() - allocations;
        if (step % 64 == 0) {
            std::this_thread::yield();
        }
    }
    return run;
}

} // namespace

TEST_CASE("thread stress: the game thread reads all debug data while rendering") {
    TestHost host;
    host.files.add("tone.wav",
                   rakit::test::make_wav(rakit::test::WavSpec(), std::vector<double>(4800, 0.25)));
    host.files.add("mix.toml", "[bus.music]\nvolume_db = -6\n[bus.master.limiter]\n");
    host.files.add("events.toml", "[events.e0]\nsounds = ['tone.wav']\nbus = 'music'\n");
    rkau_context_desc desc = host.context_desc();
    desc.max_voices = 4;
    desc.max_instances = 16;
    rkau_context* context = nullptr;
    REQUIRE(rkau_context_create(&desc, &context) == RKAU_OK);
    REQUIRE(rkau_event_file_load(context, "events.toml", 11) == RKAU_OK);
    rkau_event_id event = 0;
    REQUIRE(rkau_event_find(context, "e0", 2, &event) == RKAU_OK);
    rkau_debug_desc debug{};
    debug.struct_size = sizeof(debug);
    debug.flags = RKAU_DEBUG_ALL;
    debug.clock = rkau_debug_clock{.user_data = nullptr, .now = &steady_nanoseconds};
    REQUIRE(rkau_debug_enable(context, &debug) == RKAU_OK);

    std::atomic<bool> stop{false};
    std::atomic<std::size_t> bad_samples{0};
    std::atomic<std::size_t> blocks{0};
    std::thread audio(render_until, context, std::cref(stop), std::ref(bad_samples),
                      std::ref(blocks));
    const DebugRun run = play_and_read_debug(context, event, blocks, host.allocator);
    stop.store(true, std::memory_order_release);
    audio.join();

    CHECK(run.unexpected_results == 0);
    CHECK(run.read_allocations == 0);
    // The audio thread wrote the levels and the play positions that the reads
    // raced with.
    CHECK(run.sounding_levels > 0);
    CHECK(run.moving_voices > 0);
    CHECK(bad_samples.load() == 0);
    rkau_debug_render_times times{};
    times.struct_size = sizeof(times);
    CHECK(rkau_debug_get_render_times(context, &times) == RKAU_OK);
    CHECK(times.window_calls > 0);
    rkau_context_destroy(context);
    CHECK(host.allocator.live_allocations() == 0);
}
