// Tests of the loop points module: points and a frame count in, the loop that
// plays out.
#include "core/loop_points.hpp"
#include "rakit_test.hpp"

#include <cstdint>

using rakit::audio::frame_at;
using rakit::audio::LoopPoints;
using rakit::audio::LoopProblem;
using rakit::audio::min_loop_frames;
using rakit::audio::resolve_loop;
using rakit::audio::ResolvedLoop;

namespace {

bool is_loop(const ResolvedLoop& loop, std::uint64_t start, std::uint64_t end,
             LoopProblem problem = LoopProblem::none) {
    return loop.start == start && loop.end == end && loop.problem == problem;
}

} // namespace

TEST_CASE("loop points in the sound are the loop") {
    CHECK(is_loop(resolve_loop({.start = 100, .end = 900}, 1000, 1), 100, 900));
    CHECK(is_loop(resolve_loop({.start = 999, .end = 1000}, 1000, 1), 999, 1000));
}

TEST_CASE("loop points with no end go to the end of the sound") {
    CHECK(is_loop(resolve_loop({}, 1000, 1), 0, 1000));
    CHECK(is_loop(resolve_loop({.start = 100}, 1000, 1), 100, 1000));
}

TEST_CASE("a loop end after the sound ends at the last frame") {
    CHECK(is_loop(resolve_loop({.start = 100, .end = 1001}, 1000, 1), 100, 1000,
                  LoopProblem::end_after_sound));
}

TEST_CASE("a loop start that is not in the loop gives the whole sound") {
    for (const LoopPoints& points : {
             LoopPoints{.start = 500, .end = 500},
             LoopPoints{.start = 600, .end = 500},
             LoopPoints{.start = 1000},
             LoopPoints{.start = 2000, .end = 3000},
         }) {
        CHECK(is_loop(resolve_loop(points, 1000, 1), 0, 1000, LoopProblem::bad_points));
    }
}

TEST_CASE("a loop that is too short gives the whole sound") {
    CHECK(is_loop(resolve_loop({.start = 100, .end = 199}, 1000, 100), 0, 1000,
                  LoopProblem::too_short));
    CHECK(is_loop(resolve_loop({.start = 100, .end = 200}, 1000, 100), 100, 200));
    // The whole sound can be shorter.
    CHECK(is_loop(resolve_loop({}, 50, 100), 0, 50));
}

TEST_CASE("the loop points of a sound with no known length stay as they are") {
    CHECK(is_loop(resolve_loop({.start = 100, .end = 900}, 0, 1), 100, 900));
    CHECK(is_loop(resolve_loop({.start = 100}, 0, 1), 100, 0));
}

TEST_CASE("each frame of a long sound has its own position in seconds") {
    // 10 hours, at rates whose frames are no exact double in seconds.
    for (const std::uint32_t rate : {44100U, 48000U, 22050U}) {
        const std::uint64_t last = std::uint64_t{rate} * 36000U;
        for (std::uint64_t frame = last - 1000; frame <= last; ++frame) {
            CHECK(frame_at(static_cast<double>(frame) / rate, rate) == frame);
        }
    }
    CHECK(frame_at(0.0, 48000) == 0);
    CHECK(frame_at(1e300, 48000) == std::uint64_t{1} << 53U);
}

TEST_CASE("the shortest loop is a whole number of frames") {
    CHECK(min_loop_frames(0.25, 48000) == 12000);
    CHECK(min_loop_frames(0.01, 11025) == 111);
}
