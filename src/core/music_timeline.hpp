// The time of the music on the audio thread: the place of the section that
// plays, and the frame where the one that waits starts
// (docs/adr/0027-interactive-music.md).
#pragma once

#include "core/music_settings.hpp"
#include "core/resampler.hpp"

#include <cstdint>

namespace rakit::audio {

// A section that starts: all that the timeline must know of it.
struct SectionStart {
    // The number of its play (MusicPlace::group), never 0.
    std::uint32_t group = 0;
    // The id of the section.
    std::uint32_t section = 0;
    // The step of its voices for each output frame, as a 32.32 fixed-point
    // number of frames of its sound files, and the rate of these.
    std::uint64_t step = 0;
    std::uint32_t sample_rate = 0;
    // The length and the tempo.
    std::uint32_t bars = 1;
    std::uint32_t beats_per_bar = default_beats_per_bar;
    double bpm = 0.0;
    // When it can start.
    ChangeAt change_at = ChangeAt::bar;
    // Its fade out when the music leaves it before its end.
    std::uint32_t fade_out_frames = 0;
    // It plays one time, and then the music ends.
    bool plays_once = false;
};

// The shortest time between two lines of a grid is a quarter of a beat.
constexpr std::uint32_t quarters_per_beat = 4;
// The frame of the quarter beat `quarter` of a pass of `section`, a whole one,
// with the same rounding as for the passes of the voices. It is the only step
// from beats to frames.
[[nodiscard]] std::uint64_t frame_of_quarter(const SectionStart& section,
                                             std::uint32_t quarter) noexcept;
[[nodiscard]] inline std::uint64_t frame_of_beat(const SectionStart& section,
                                                 std::uint32_t beat) noexcept {
    return frame_of_quarter(section, beat * quarters_per_beat);
}
// The last line of a grid with `quarters` quarter beats between its lines up to
// `frame`, a frame of a pass of `section`: the count of its lines before.
[[nodiscard]] std::uint32_t line_before(const SectionStart& section, std::uint32_t quarters,
                                        std::uint64_t frame) noexcept;

// When the music changes next.
struct NextChange {
    static constexpr std::uint64_t never = ~std::uint64_t{0};
    // The output frames up to the change, or `never`.
    std::uint64_t frames = never;
    // The section that plays gets to its end there.
    bool at_end = false;
};

// What the game thread knows of the music on the audio thread.
struct MusicState {
    // The group that started last, and whether it plays now: not after its end
    // or a stop.
    std::uint32_t started = 0;
    bool plays = false;
    // It followed another group at the end of that one.
    bool followed_end = false;
};

struct SectionChange {
    // The group that the music leaves, or 0 when no music played.
    std::uint32_t old_group = 0;
    // The music leaves it at its end, and else with this fade.
    bool at_end = false;
    std::uint32_t fade_out_frames = 0;
    // The group that starts, or 0 when the music ends.
    std::uint32_t new_group = 0;
    // The place of the first output frame in the new section, as a 32.32
    // fixed-point number of its frames: the change is between two output
    // frames when the sample rates are not the same.
    std::uint64_t position = 0;
};

// Only the audio thread uses it. The caller moves it on together with the
// voices of the music, and never over the next change.
class MusicTimeline {
  public:
    // The group that plays, and the one that waits for its start, or 0.
    [[nodiscard]] std::uint32_t playing() const noexcept { return playing_.group; }
    [[nodiscard]] std::uint32_t waiting() const noexcept { return waiting_.group; }

    // The section that plays, whose group is 0 with no music, and its place: a
    // frame of its sound files.
    [[nodiscard]] const SectionStart& section() const noexcept { return playing_; }
    [[nodiscard]] double position() const noexcept {
        return static_cast<double>(frame_) +
               (static_cast<double>(fraction_) /
                static_cast<double>(std::uint64_t{1} << position_fraction_bits));
    }

    // Lets `section` wait for its start, in place of the one that waited.
    void wait_for(const SectionStart& section) noexcept { waiting_ = section; }
    // Takes the section with `group` back when it waits, and gives false when
    // it does not.
    bool cancel(std::uint32_t group) noexcept;
    // Changes how the music leaves the group `group` when it plays now: its
    // fade out, and whether the music ends after its pass.
    void set_leave(std::uint32_t group, std::uint32_t fade_out_frames, bool plays_once) noexcept;
    // The music stopped: a section that waits starts at once.
    void stop() noexcept { playing_ = SectionStart(); }

    [[nodiscard]] NextChange next_change() const noexcept;
    // The output frames up to the next line for a sound that starts at
    // `start_at`, 0 for a line that comes now. With no music, all sounds start
    // now.
    [[nodiscard]] std::uint64_t frames_to_line(StartAt start_at) const noexcept;
    // Makes the section that waits the one that plays, or ends the music when
    // none waits. `at_end` is the one of next_change(). A caller that does not
    // wait for the next change gives false.
    SectionChange change(bool at_end) noexcept;
    // Moves the section that plays `frames` output frames on.
    void advance(std::uint32_t frames) noexcept;

  private:
    // The quarter beats between two lines where a section with `change_at` can
    // start.
    [[nodiscard]] std::uint32_t quarters_between_lines(ChangeAt change_at) const noexcept;
    // The next line of a grid with `quarters` quarter beats between its lines,
    // after the place of now.
    [[nodiscard]] std::uint64_t frame_of_next_line(std::uint32_t quarters) const noexcept;
    // The first output frame at a line of the grid or after it is on the line.
    [[nodiscard]] bool is_on_line(std::uint32_t quarters) const noexcept;
    // The output frames from now to the first one at `target` or after it, a
    // frame of this pass that comes later.
    [[nodiscard]] std::uint64_t frames_up_to(std::uint64_t target) const noexcept;
    // The place after the last line of a grid with `quarters` quarter beats
    // between its lines, as a 32.32 number of frames.
    [[nodiscard]] std::uint64_t position_after_line(std::uint32_t quarters) const noexcept;

    SectionStart playing_;
    SectionStart waiting_;
    // The frames of a pass of the section that plays, and its place there: the
    // frame and its fraction.
    std::uint64_t pass_frames_ = 0;
    std::uint64_t frame_ = 0;
    std::uint64_t fraction_ = 0;
};

} // namespace rakit::audio
