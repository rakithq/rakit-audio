// The mono output of the context, for a player who hears with one ear
// (docs/adr/0023-mono-output.md).
#pragma once

#include <cstdint>

namespace rakit::audio {

// The time of the change to mono and back.
constexpr double mono_ramp_seconds = 0.02;

// Mixes all speakers into one signal on front left and front right, and moves
// to it and back in a straight ramp. Only the audio thread uses it.
class MonoMix {
  public:
    // `ramp_frames` is the length of the ramp, 1 or more.
    explicit MonoMix(std::uint32_t ramp_frames) noexcept : ramp_frames_(ramp_frames) {}

    void set(bool mono) noexcept { mono_ = mono; }

    // Changes interleaved frames in place, and moves the ramp on. With mono
    // off, it does not change them.
    void process(float* frames, std::uint32_t frame_count, std::uint32_t channel_count) noexcept;

  private:
    std::uint32_t ramp_frames_;
    // The part of the mono signal in the output, in frames of the ramp: 0 for
    // the speakers, all of them for mono.
    std::uint32_t level_ = 0;
    bool mono_ = false;
};

} // namespace rakit::audio
