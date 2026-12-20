// Tests of the resampler module: frames of a sound and a play position in,
// one interpolated frame out.
#include "core/resampler.hpp"
#include "rakit_test.hpp"

#include <array>
#include <cstdint>

using rakit::audio::resample;
using rakit::audio::SoundFrames;
using rakit::audio::StereoFrame;

namespace {

// A position of `frame` frames and `fraction` (in 1/4 steps) of a frame.
std::uint64_t at(std::uint64_t frame, std::uint64_t quarters = 0) {
    return (frame << 32U) | (quarters << 30U);
}

float left_at(const SoundFrames& sound, std::uint64_t position, bool loop = false) {
    return resample(sound, position, loop).left;
}

} // namespace

TEST_CASE("resampler gives the frames of the sound at whole positions") {
    const std::array<float, 5> samples = {0.5F, -0.25F, 1.0F, 0.125F, -1.0F};
    const SoundFrames sound{.samples = samples.data(), .frame_count = 5, .channel_count = 1};
    std::uint64_t frame = 0;
    for (const float sample : samples) {
        CHECK(left_at(sound, at(frame)) == sample);
        ++frame;
    }
}

TEST_CASE("resampler follows a straight line and a parabola exactly between frames") {
    const std::array<float, 6> line = {0.0F, 0.25F, 0.5F, 0.75F, 1.0F, 1.25F};
    const SoundFrames ramp{.samples = line.data(), .frame_count = 6, .channel_count = 1};
    CHECK(left_at(ramp, at(2, 1)) == 0.5625F);
    CHECK(left_at(ramp, at(2, 2)) == 0.625F);
    // y = (i / 4)^2 at i = 0 to 5: at 2.5 the curve gives 0.390625.
    const std::array<float, 6> square = {0.0F, 0.0625F, 0.25F, 0.5625F, 1.0F, 1.5625F};
    const SoundFrames parabola{.samples = square.data(), .frame_count = 6, .channel_count = 1};
    CHECK(left_at(parabola, at(2, 2)) == 0.390625F);
    CHECK(left_at(parabola, at(1, 1)) == 0.09765625F);
}

TEST_CASE("resampler uses silence before the first and after the last frame") {
    const std::array<float, 2> samples = {0.5F, 0.25F};
    const SoundFrames sound{.samples = samples.data(), .frame_count = 2, .channel_count = 1};
    // Worked by hand on the curve through 0, 0.5, 0.25, 0 and 0.5, 0.25, 0, 0.
    CHECK(left_at(sound, at(0, 2)) == 0.421875F);
    CHECK(left_at(sound, at(1, 2)) == 0.109375F);
}

TEST_CASE("resampler of a loop uses the frames from the other end") {
    const std::array<float, 2> samples = {0.5F, 0.25F};
    const SoundFrames sound{.samples = samples.data(), .frame_count = 2, .channel_count = 1};
    // The curve through 0.25, 0.5, 0.25, 0.5 and 0.5, 0.25, 0.5, 0.25.
    CHECK(left_at(sound, at(0, 2), true) == 0.375F);
    CHECK(left_at(sound, at(1, 2), true) == 0.375F);
    const std::array<float, 1> one = {0.75F};
    const SoundFrames single{.samples = one.data(), .frame_count = 1, .channel_count = 1};
    CHECK(left_at(single, at(0, 1), true) == 0.75F);
}

TEST_CASE("resampler reads the two channels of a stereo sound apart, and mono on both") {
    const std::array<float, 8> samples = {0.0F, 1.0F, 0.25F, 0.75F, 0.5F, 0.5F, 0.75F, 0.25F};
    const SoundFrames stereo{.samples = samples.data(), .frame_count = 4, .channel_count = 2};
    const StereoFrame frame = resample(stereo, at(1, 2), false);
    CHECK(frame.left == 0.375F);
    CHECK(frame.right == 0.625F);
    const std::array<float, 4> mono_samples = {0.0F, 0.25F, 0.5F, 0.75F};
    const SoundFrames mono{.samples = mono_samples.data(), .frame_count = 4, .channel_count = 1};
    const StereoFrame both = resample(mono, at(1, 2), false);
    CHECK(both.left == 0.375F);
    CHECK(both.right == 0.375F);
}
