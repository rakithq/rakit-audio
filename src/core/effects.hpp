// The built-in effects of the buses: the low-pass and high-pass filters and
// the limiter (docs/adr/0010-bus-graph-filters-and-limiter.md). Each effect
// changes interleaved frames in place, never allocates and never waits, so
// that the audio thread can use it.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace rakit::audio {

// The most channels of an output frame (7.1).
constexpr std::uint32_t max_channels = 8;

// The lowest cutoff of a filter, and the highest as a part of the sample
// rate.
constexpr double min_cutoff_hz = 10.0;
constexpr double max_cutoff_part = 0.45;

// The highest cutoff of a filter at `sample_rate`.
[[nodiscard]] constexpr double max_cutoff_hz(double sample_rate) noexcept {
    return max_cutoff_part * sample_rate;
}

enum class FilterKind : std::uint8_t {
    low_pass,
    high_pass,
};

// The coefficients of the state-variable form of a 2-pole Butterworth
// filter, the same ones for low-pass and high-pass.
struct FilterCoefficients {
    double a1 = 0.0;
    double a2 = 0.0;
    double a3 = 0.0;
};

// A 2-pole Butterworth filter for the channels of a bus: 12 dB per octave,
// -3 dB at its cutoff. It is the state-variable form of the
// topology-preserving transform (Vadim Zavalishin, "The Art of VA Filter
// Design", 2012) with the cutoff prewarped, so that the cutoff is exact at
// each sample rate and can move while the filter plays. The math is in double
// precision, so that a low cutoff at a high sample rate stays exact.
class Filter {
  public:
    // A cutoff that moves gets new coefficients after this many frames.
    static constexpr std::uint32_t step_frames = 8;

    // A filter that passes the frames with no change, for all time.
    Filter() noexcept = default;
    // A filter of `kind` with its cutoff at `cutoff_hz`, from min_cutoff_hz
    // to max_cutoff_hz(sample_rate), or 0 for a filter that is off and
    // passes the frames with no change. `ramp_frames`, 1 or more, is the
    // shortest time of a move by one octave, and of the change between the
    // frames with and without the filter.
    Filter(FilterKind kind, double cutoff_hz, double sample_rate,
           std::uint32_t ramp_frames) noexcept;

    // Moves the cutoff to `cutoff_hz` over `frames` frames, in a straight
    // line in octaves, but not faster than one octave for each ramp. A filter
    // that is off starts fully open: a low-pass filter at the highest cutoff,
    // a high-pass filter at the lowest one. The cutoff 0 moves the filter
    // until it is fully open, and then turns it off.
    void set_cutoff(double cutoff_hz, std::uint32_t frames) noexcept;

    // Goes on from `old`, a filter of the same kind: with its move when the
    // cutoff is the same, else with a move of `frames` frames or more to the
    // cutoff of this one.
    void take_over(const Filter& old, std::uint32_t frames) noexcept;

    // Filters `frame_count` interleaved frames of `channel_count` channels
    // (at most max_channels) in place. Each channel has its own state.
    void process(float* frames, std::uint32_t frame_count, std::uint32_t channel_count) noexcept;

    // True when silence in gives silence out: the state of each channel is
    // zero. A tail far below the smallest audible level becomes zero, so
    // that the filter does not work on subnormal numbers.
    [[nodiscard]] bool is_silent() const noexcept;
    // True while a set_cutoff() needs more frames.
    [[nodiscard]] bool is_moving() const noexcept;

  private:
    // The cutoff at the end of the moves, or 0 for a filter that is off then.
    [[nodiscard]] double wanted_cutoff() const noexcept { return on_ && !closing_ ? target_ : 0.0; }
    // The cutoff at which the filter changes the sound the least.
    [[nodiscard]] double open_cutoff() const noexcept;
    // Moves the cutoff on by `frames` frames.
    void glide(std::uint32_t frames) noexcept;
    // The part of filtered frames in the output at the end of the moves, in
    // frames of the ramp: 0 for a filter that turns off and is fully open.
    [[nodiscard]] std::uint32_t wet_target() const noexcept;
    // Filters frames with constant coefficients. The output is the filtered
    // frames, or with `Mixed` a mix of them and the frames before, with
    // `wet_step` more filtered frames of the ramp for each frame.
    template <bool LowPass, bool Mixed>
    void run(float* frames, std::uint32_t frame_count, std::uint32_t channel_count,
             double wet_step) noexcept;
    // run() for `Channels` channels next to each other, from `first_channel`
    // on.
    template <bool LowPass, bool Mixed, std::uint32_t Channels>
    void run_channels(float* frames, std::uint32_t first_channel, std::uint32_t frame_count,
                      std::uint32_t channel_count, double wet_step) noexcept;

    FilterKind kind_ = FilterKind::low_pass;
    bool on_ = false;
    // The filter turns off when it is fully open.
    bool closing_ = false;
    double sample_rate_ = 0.0;
    std::uint32_t ramp_frames_ = 1;
    // The cutoff now and at the end of the glide, and the frames left.
    double cutoff_ = 0.0;
    double target_ = 0.0;
    std::uint32_t glide_left_ = 0;
    // The part of filtered frames in the output, in frames of the ramp:
    // ramp_frames_ for all.
    std::uint32_t wet_frames_ = 0;
    FilterCoefficients coefficients_;
    // The two integrator states, for each channel.
    std::array<std::array<double, 2>, max_channels> state_{};
};

// The filters of one voice: a low-pass and a high-pass filter, each one on
// or off from start() on, on the two channels of the voice. Each
// one is the 2-pole Butterworth filter of Filter. A change of a cutoff moves in
// octaves, at most one octave for each ramp length, with new coefficients
// for each part of step_frames frames.
class VoiceFilter {
  public:
    static constexpr std::uint32_t step_frames = 8;

    // Starts with the cutoffs `low_pass_hz` and `high_pass_hz`, 0 for a
    // filter that is off, and a state of silence. Each cutoff stays from
    // min_cutoff_hz to max_cutoff_hz(sample_rate). A change moves over
    // `ramp_frames` frames for each octave, at least one.
    void start(double low_pass_hz, double high_pass_hz, double sample_rate,
               std::uint32_t ramp_frames) noexcept;
    // Moves the cutoffs of the filters that are on to new values, from the
    // cutoffs at this time: over one ramp for each octave of the largest
    // move, at least one.
    void set(double low_pass_hz, double high_pass_hz) noexcept;
    // True when the cutoffs are these values, or move to them.
    [[nodiscard]] bool has_cutoffs(double low_pass_hz, double high_pass_hz) const noexcept;
    // True when the filters that are on are the ones that these cutoffs need.
    [[nodiscard]] bool has_filters(double low_pass_hz, double high_pass_hz) const noexcept {
        return low_.on == (low_pass_hz > 0.0) && high_.on == (high_pass_hz > 0.0);
    }
    // True when a filter is on.
    [[nodiscard]] bool active() const noexcept { return low_.on || high_.on; }
    // Filters `frame_count` interleaved frames of 2 channels in place. When
    // `mono` is true, the two channels are the same: only the first one is
    // filtered, and the second one keeps its value.
    void process(float* frames, std::uint32_t frame_count, bool mono) noexcept;

  private:
    struct Stage {
        bool on = false;
        // The cutoff now and at the end of the ramp.
        double cutoff = 0.0;
        double target = 0.0;
        FilterCoefficients coefficients;
        // The two integrator states, for each channel.
        std::array<std::array<double, 2>, 2> state{};
    };

    // Starts `stage` at `cutoff_hz`, or off for 0.
    void start_stage(Stage& stage, double cutoff_hz) const noexcept;
    // Moves the cutoffs on by `frames` frames of the ramp.
    void glide(std::uint32_t frames) noexcept;
    [[nodiscard]] double clamp_cutoff(double cutoff_hz) const noexcept;
    template <std::uint32_t Channels, bool LowPass>
    static void process_stage(Stage& stage, float* frames, std::uint32_t frame_count) noexcept;

    Stage low_;
    Stage high_;
    double sample_rate_ = 0.0;
    std::uint32_t ramp_frames_ = 1;
    // The frames left of the ramp.
    std::uint32_t ramp_left_ = 0;
};

struct LimiterSettings {
    // The highest level of the output, in dB of full scale.
    double ceiling_db = -1.0;
    // The time constant of the release: after a peak, the gain closes 63%
    // of the distance back to 1 in this time.
    double release_ms = 100.0;
};

// The look-ahead of the limiter in seconds. The limiter delays its output by
// this time.
constexpr double limiter_lookahead_seconds = 0.0015;
// The largest look-ahead in frames: the one at the highest sample rate
// (192,000 frames per second).
constexpr std::uint32_t max_lookahead_frames = 288;

// A look-ahead peak limiter. It delays the frames by its look-ahead, and
// lowers the gain of all channels together early enough that no sample goes
// above the ceiling. A hard clip at the ceiling is the last guard against
// rounding.
class Limiter {
  public:
    Limiter(const LimiterSettings& settings, double sample_rate,
            std::uint32_t channel_count) noexcept;

    // Limits `frame_count` interleaved frames in place. The output frames
    // are the input frames of delay_frames() earlier.
    void process(float* frames, std::uint32_t frame_count) noexcept;

    // Goes on from `old`, a limiter of the same output: with the frames in
    // its delay and its gain, and a ceiling that moves to the one of this
    // limiter over `frames` frames, 1 or more.
    void take_over(const Limiter& old, std::uint32_t frames) noexcept;

    // The delay of the output in frames.
    [[nodiscard]] std::uint32_t delay_frames() const noexcept { return lookahead_; }

  private:
    // The lowest gain that the look-ahead window needs, after `needed` is
    // the gain that the newest frame needs.
    [[nodiscard]] double window_minimum(double needed) noexcept;
    // Moves the ceiling on by one frame.
    void step_ceiling() noexcept;

    float ceiling_;
    // The highest level of the frame that leaves the delay now: the ceiling,
    // or while it falls, the one when the frame came.
    float highest_;
    // A straight move of the ceiling: its ends, its length, and its frames so
    // far, which count on until the last frame from before its end left the
    // delay.
    float ceiling_start_;
    float ceiling_end_;
    std::uint32_t ceiling_frames_ = 0;
    std::uint32_t ceiling_frame_ = 0;
    bool ceiling_moves_ = false;
    double release_;
    std::uint32_t channel_count_;
    std::uint32_t lookahead_;
    // The window of the gain minimum and of its average: lookahead_ + 1
    // frames, so that the average at each frame stays below the gain that
    // the frame leaving the delay needs.
    std::uint32_t window_;
    double gain_ = 1.0;
    // The frames that wait in the delay, as a ring.
    std::array<float, std::size_t{max_lookahead_frames} * max_channels> delay_{};
    std::uint32_t delay_position_ = 0;
    // The minimum of the needed gains over the window: a queue of rising
    // values with the frame number of each one, as a ring.
    std::array<double, max_lookahead_frames + 1> minimum_values_{};
    std::array<std::uint64_t, max_lookahead_frames + 1> minimum_frames_{};
    std::uint32_t minimum_first_ = 0;
    std::uint32_t minimum_count_ = 0;
    std::uint64_t frame_number_ = 0;
    // The last `window_` minimum values, as a ring, and their sum.
    std::array<double, max_lookahead_frames + 1> average_values_{};
    std::uint32_t average_position_ = 0;
    double average_sum_ = 0.0;
};

} // namespace rakit::audio
