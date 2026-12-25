// Stress tests of the desktop streams: game threads play, stop and update,
// audio threads render, and the read thread reads real files. CI runs them
// with ThreadSanitizer.
#include "golden_audio.hpp"
#include "rakit_audio.h"
#include "rakit_audio_desktop.h"
#include "rakit_test.hpp"
#include "temporary_folder.hpp"
#include "test_host.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

using rakit::test::TemporaryFolder;
using rakit::test::TestHost;

namespace {

// One game with its context, its game thread and its audio thread. The
// streams can be of more than one game.
class Game {
  public:
    Game(rkau_desktop_files* files, rkau_desktop_streams* streams) {
        rkau_context_desc desc = host_.context_desc();
        rkau_desktop_files_get_interface(files, &desc.files);
        rkau_desktop_streams_get_interface(streams, &desc.streams);
        // Small blocks and few streams, so that reads and late blocks happen
        // often.
        desc.max_streams = 6;
        desc.max_voices = 8;
        desc.max_instances = 16;
        desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
        desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
        ok_ = rkau_context_create(&desc, &context_) == RKAU_OK &&
              rkau_event_file_load(context_, "events.toml", 11) == RKAU_OK &&
              rkau_event_find(context_, "once", 4, events_.data()) == RKAU_OK &&
              rkau_event_find(context_, "loop", 4, &events_[1]) == RKAU_OK;
    }
    // Null after a destroy that worked.
    ~Game() { rkau_context_destroy(context_); }
    Game(const Game&) = delete;
    Game& operator=(const Game&) = delete;
    Game(Game&&) = delete;
    Game& operator=(Game&&) = delete;

    [[nodiscard]] bool ok() const noexcept { return ok_; }

    // The game thread: plays and stops for `steps` updates, while an audio
    // thread of its own renders.
    void run(std::size_t steps) {
        std::atomic<bool> stop{false};
        std::thread audio([this, &stop] { render_until(stop); });
        std::array<rkau_instance, 4> recent{};
        for (std::size_t step = 0; step < steps || loud_blocks_.load() < 300; ++step) {
            if (step > steps * 100) {
                break;
            }
            rkau_instance instance = 0;
            count(rkau_event_play_at(context_, events_.at(step % 2),
                                     static_cast<double>(step % 5) * 0.13, &instance));
            count(rkau_instance_stop(context_, recent.at(step % 4), 0.001F));
            recent.at(step % 4) = instance;
            // Some frames of the game are longer than others.
            for (std::size_t update = 0; update <= step % 3; ++update) {
                count(rkau_context_update(context_, 1.0F / 60.0F));
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
        }
        stop.store(true);
        audio.join();
    }

    // Sends the first reads of some streams.
    void start_reads() {
        for (std::size_t play = 0; play < 6; ++play) {
            count(rkau_event_play(context_, events_.at(play % 2), nullptr));
        }
        count(rkau_context_update(context_, 0.0F));
    }

    rkau_result destroy() {
        const rkau_result result = rkau_context_destroy(context_);
        if (result == RKAU_OK) {
            context_ = nullptr;
        }
        return result;
    }

    // Results that are not allowed, and samples that are not finite.
    [[nodiscard]] std::size_t problems() const noexcept { return problems_ + bad_samples_.load(); }
    [[nodiscard]] std::size_t loud_blocks() const noexcept { return loud_blocks_.load(); }
    [[nodiscard]] const TestHost& host() const noexcept { return host_; }

  private:
    void render_until(const std::atomic<bool>& stop) {
        std::vector<float> block(std::size_t{256} * 2);
        while (!stop.load()) {
            rkau_context_render(context_, block.data(), 256);
            for (const float sample : block) {
                bad_samples_ += std::isfinite(sample) ? 0U : 1U;
            }
            loud_blocks_ += rakit::test::peak(block) > 0.01F ? 1U : 0U;
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
    }
    void count(rkau_result result) {
        // Null instances, old instances and full pools happen often here.
        if (result != RKAU_OK && result != RKAU_ERROR_POOL_FULL &&
            result != RKAU_ERROR_STALE_HANDLE && result != RKAU_ERROR_INVALID_ARGUMENT) {
            ++problems_;
        }
    }

    TestHost host_;
    rkau_context* context_ = nullptr;
    std::array<rkau_event_id, 2> events_{};
    bool ok_ = false;
    std::size_t problems_ = 0;
    std::atomic<std::size_t> bad_samples_{0};
    std::atomic<std::size_t> loud_blocks_{0};
};

// The files of the games: one sound that plays once and in a loop.
void write_files(const TemporaryFolder& folder) {
    std::ignore =
        folder.write(u8"music.ogg", rakit::test::golden_bytes("input_vorbis_sweep_mono.ogg"));
    std::ignore =
        folder.write(u8"events.toml", "[events.once]\nsounds = ['music.ogg']\nload = 'stream'\n"
                                      "[events.loop]\nsounds = ['music.ogg']\nload = 'stream'\n"
                                      "loop = true\nloop_start = 5000\nloop_end = 20000\n");
}

// The state of a game after the stop of its streams.
void check_end(Game& game) {
    CHECK(game.destroy() == RKAU_OK);
    CHECK(game.problems() == 0);
    CHECK(game.loud_blocks() >= 300);
    CHECK(game.host().diagnostics.text().empty());
    CHECK(game.host().allocator.live_allocations() == 0);
}

// Stops the streams `wait` after the game started some reads.
void stop_after(rkau_desktop_files* files, std::chrono::microseconds wait) {
    rkau_desktop_streams* streams = nullptr;
    REQUIRE(rkau_desktop_streams_create(files, &streams) == RKAU_OK);
    {
        Game game(files, streams);
        REQUIRE(game.ok());
        game.start_reads();
        const auto end = std::chrono::steady_clock::now() + wait;
        while (std::chrono::steady_clock::now() < end) {
            std::this_thread::yield();
        }
        REQUIRE(rkau_desktop_streams_stop(streams) == RKAU_OK);
        REQUIRE(game.destroy() == RKAU_OK);
        REQUIRE(game.problems() == 0);
    }
    REQUIRE(rkau_desktop_streams_destroy(streams) == RKAU_OK);
}

} // namespace

TEST_CASE("thread stress: two games stream files through one read thread") {
    const TemporaryFolder folder("streams_stress");
    write_files(folder);
    const std::string root = folder.path();
    rkau_desktop_files* files = nullptr;
    rkau_desktop_streams* streams = nullptr;
    REQUIRE(rkau_desktop_files_create(root.data(), root.size(), &files) == RKAU_OK);
    REQUIRE(rkau_desktop_streams_create(files, &streams) == RKAU_OK);
    {
        Game first(files, streams);
        Game second(files, streams);
        REQUIRE(first.ok());
        REQUIRE(second.ok());
        std::thread other([&second] { second.run(150); });
        first.run(150);
        other.join();
        // The reads of the last updates can still run.
        CHECK(rkau_desktop_streams_stop(streams) == RKAU_OK);
        check_end(first);
        check_end(second);
    }
    CHECK(rkau_desktop_streams_destroy(streams) == RKAU_OK);
    CHECK(rkau_desktop_files_destroy(files) == RKAU_OK);
}

TEST_CASE("thread stress: a game stops the desktop streams at any moment of their reads") {
    const TemporaryFolder folder("streams_stops");
    write_files(folder);
    const std::string root = folder.path();
    rkau_desktop_files* files = nullptr;
    REQUIRE(rkau_desktop_files_create(root.data(), root.size(), &files) == RKAU_OK);
    for (int round = 0; round < 100; ++round) {
        // Another place in the reads in each round.
        stop_after(files, std::chrono::microseconds(round * 5));
    }
    CHECK(rkau_desktop_files_destroy(files) == RKAU_OK);
}
