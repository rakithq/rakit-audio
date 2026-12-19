// Tests of the desktop clock for the render times of the debug tools.
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_audio_desktop.h"
#include "rakit_test.hpp"

#include <chrono>
#include <cstdint>
#include <thread>

TEST_CASE("desktop clock moves on with the time in nanoseconds") {
    rkau_debug_clock clock{};
    REQUIRE(rkau_desktop_clock_get(&clock) == RKAU_OK);
    REQUIRE(clock.now != nullptr);
    const std::uint64_t before = clock.now(clock.user_data);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const std::uint64_t after = clock.now(clock.user_data);
    CHECK(after - before >= 19000000U);
    CHECK(after - before < 5000000000U);
}

TEST_CASE("desktop clock rejects a null output") {
    CHECK(rkau_desktop_clock_get(nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
}
