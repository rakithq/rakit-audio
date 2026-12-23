// Tests of the published words of the debug data: the reader gets the
// values of one complete write, and the values of its last read while a
// write is in progress.
#include "core/debug_data.hpp"
#include "core/memory_meter.hpp"
#include "core/published_words.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"

#include <array>
#include <atomic>
#include <cstdint>

using rakit::audio::debug_window_frames;
using rakit::audio::MemoryMeter;
using rakit::audio::PublishedWords;

namespace {

using Pair = std::array<std::uint64_t, 2>;

struct Words {
    std::array<std::atomic<std::uint64_t>, 2> shared{};
    std::array<std::uint64_t, 2> last_read{};
    PublishedWords published{shared, last_read};

    void write(std::uint64_t first, std::uint64_t second) {
        published.begin_write();
        published.write(0, first);
        published.write(1, second);
        published.end_write();
    }

    [[nodiscard]] std::array<std::uint64_t, 2> read() const {
        std::array<std::uint64_t, 2> out{};
        published.read(0, out);
        return out;
    }
};

} // namespace

TEST_CASE("published words: a read gets the values of the last complete write") {
    Words words;
    CHECK(words.read() == Pair({0, 0}));
    words.write(3, 4);
    CHECK(words.read() == Pair({3, 4}));
}

TEST_CASE("published words: a read during a write gets the values of the last read") {
    Words words;
    words.write(3, 4);
    CHECK(words.read() == Pair({3, 4}));
    words.published.begin_write();
    words.published.write(0, 5);
    CHECK(words.read() == Pair({3, 4}));
    words.published.write(1, 6);
    words.published.end_write();
    CHECK(words.read() == Pair({5, 6}));
}

TEST_CASE("debug window frames: 100 ms, rounded up") {
    CHECK(debug_window_frames(48000) == 4800);
    CHECK(debug_window_frames(11025) == 1103);
    CHECK(debug_window_frames(1) == 1);
}

TEST_CASE("memory meter: the peak stays after the memory goes") {
    rakit::test::CountingAllocator host;
    const auto callbacks = MemoryMeter::create(host.interface());
    REQUIRE(callbacks.has_value());
    const rkau_allocator& meter = *callbacks;
    void* big = meter.allocate(meter.user_data, 1000, 8, RKAU_MEMORY_TAG_TEMPORARY);
    REQUIRE(big != nullptr);
    meter.deallocate(meter.user_data, big, 1000, 8, RKAU_MEMORY_TAG_TEMPORARY);
    void* small = meter.allocate(meter.user_data, 10, 8, RKAU_MEMORY_TAG_TEMPORARY);
    REQUIRE(small != nullptr);
    const MemoryMeter::Stats stats = MemoryMeter::of(meter).stats(RKAU_MEMORY_TAG_TEMPORARY);
    CHECK(stats.current == 10);
    CHECK(stats.peak == 1000);
    meter.deallocate(meter.user_data, small, 10, 8, RKAU_MEMORY_TAG_TEMPORARY);
    MemoryMeter::destroy(meter);
}
