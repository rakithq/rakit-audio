// The reverb of a bus: a feedback delay network
// (docs/adr/0014-reverb-sends-and-ducking.md). It changes interleaved frames
// in place, never allocates and never waits, so that the audio thread can
// use it.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio {

// The longest pre-delay of a reverb.
constexpr double max_pre_delay_ms = 200.0;

constexpr double default_decay_seconds = 1.5;
constexpr double default_room_size = 0.5;
constexpr double default_damping = 0.5;
constexpr double default_pre_delay_ms = 10.0;

struct ReverbSettings {
    // The time in which the low frequencies of the tail fall by 60 dB.
    double decay_seconds = default_decay_seconds;
    // The time between the echoes, from 0 (a small room) to 1 (a large
    // hall).
    double room_size = default_room_size;
    // How much faster the high frequencies fall, from 0 (not faster) to 1:
    // the decay time at 5 kHz is (1 - 0.9 * damping) * decay_seconds.
    double damping = default_damping;
    // The time before the first echo, on top of the one of the room size.
    double pre_delay_ms = default_pre_delay_ms;
};

// A reverb with two inputs, left and right. Each input goes through a
// pre-delay and four all-pass filters that make one echo into many, then
// into four of eight delay lines. The output of the lines loses level, goes
// through a matrix that mixes all lines and keeps the energy, loses high
// frequencies, and goes back into the lines. So the tail is stable for each
// setting, and its decay time is exact.
class Reverb {
  public:
    // The number of float values of work memory that a reverb needs at
    // `sample_rate`, for the largest room and the longest pre-delay, so that
    // the settings do not change the size.
    [[nodiscard]] static std::size_t memory_size(double sample_rate) noexcept;

    // `memory` has memory_size(sample_rate) values, and only the reverb uses
    // it. `channel_count` is 2, 6 or 8.
    Reverb(const ReverbSettings& settings, double sample_rate, std::uint32_t channel_count,
           std::span<float> memory) noexcept;

    // Replaces `frame_count` interleaved frames by the echoes of them and of
    // the frames before: the frames themselves do not come out. The center
    // channel goes to both inputs, and the low frequency channel to none.
    // The echoes play on all channels except these two.
    void process(float* frames, std::uint32_t frame_count) noexcept;

    // Moves the decay time or the damping to a new value, in the limits of the
    // mix file, over `frames` frames, 1 or more. The tail that plays keeps
    // its level, and then falls in the new time. The gains move in a straight
    // line, so the tail stays stable and does not click.
    void set_decay_seconds(double decay_seconds, std::uint32_t frames) noexcept;
    void set_damping(double damping, std::uint32_t frames) noexcept;
    // Moves both. A move that goes to the same values goes on.
    void set_levels(double decay_seconds, double damping, std::uint32_t frames) noexcept;

    // Fades the input in over `frames` frames, 1 or more, for a reverb that
    // starts while its bus plays: the first echoes do not click.
    void fade_in(std::uint32_t frames) noexcept;

    // True while a change of a setting needs more frames.
    [[nodiscard]] bool is_moving() const noexcept { return frames_left_ > 0; }

    // True when silence in gives silence out: the tail ended, and all
    // memory is zero.
    [[nodiscard]] bool is_silent() const noexcept { return frames_to_silence_ == 0; }

  private:
    static constexpr std::size_t line_count = 8;
    static constexpr std::size_t input_count = 2;
    static constexpr std::size_t diffuser_count = 4;

    // A ring of samples. A read before the write of the same frame gives the
    // sample of `length` frames before.
    struct Ring {
        float* samples = nullptr;
        std::uint32_t length = 1;
        std::uint32_t position = 0;

        [[nodiscard]] float read() const noexcept { return samples[position]; }
        void write(float sample) noexcept {
            samples[position] = sample;
            ++position;
            position = position == length ? 0 : position;
        }
    };

    // The pre-delay and the all-pass filters of one input.
    struct Input {
        Ring pre_delay;
        std::array<Ring, diffuser_count> diffusers;
    };

    // The numbers that the decay time and the damping give.
    struct Levels {
        // The low-pass filter of each line, as the part of its state that
        // stays for each frame.
        std::array<float, line_count> damping{};
        // The gain of each line.
        std::array<float, line_count> gains{};
        float input_gain = 0.0F;
        // The gain of the samples before all delays: 1, or less in fade_in().
        float fade = 1.0F;
    };

    // The levels of the settings of now.
    [[nodiscard]] Levels find_levels() const noexcept;
    // Moves levels_ to the levels of the settings over `frames` frames.
    void move_levels(std::uint32_t frames) noexcept;
    // Moves levels_ on by one frame.
    void step_levels() noexcept;
    // process() for frames in which the levels all move, or all stay.
    template <bool Moving> void run(float* frames, std::uint32_t frame_count) noexcept;

    // The sample of one input of the network for `sample`. It adds the size
    // of each value that it writes to `written`.
    static float diffuse(Input& input, float sample, float& written) noexcept;

    std::uint32_t channel_count_;
    double sample_rate_;
    double decay_seconds_;
    double damping_;
    std::array<Input, input_count> inputs_;
    std::array<Ring, line_count> lines_;
    // The state of the low-pass filter of each line.
    std::array<float, line_count> damped_{};
    // The levels of now, the ones at the end of a move, the change for each
    // frame, and the frames left.
    Levels levels_;
    Levels target_;
    Levels step_;
    std::uint32_t frames_left_ = 0;
    // The frames after which a sample has left all rings, and the frames left
    // until that when each value that the reverb writes is zero.
    std::uint32_t memory_frames_ = 0;
    std::uint32_t frames_to_silence_ = 0;
};

} // namespace rakit::audio
