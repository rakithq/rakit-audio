// The loop points of a sound and the start position of a play
// (docs/adr/0024-start-position-and-loop-points.md).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>

namespace rakit::audio {

// The loop points of an event or of a sound file, in frames of the sound.
struct LoopPoints {
    std::uint64_t start = 0;
    // The frame after the last one of the loop, or 0 for the end of the
    // sound.
    std::uint64_t end = 0;

    friend bool operator==(const LoopPoints&, const LoopPoints&) = default;
};

// What tells the loop of a play in its sound: one sound can have many loops.
struct LoopKey {
    // The loop points of the event, or none for those of the sound file.
    std::optional<LoopPoints> points;
    // The length of the section of music, or 0 for a sound event.
    double section_seconds = 0.0;

    friend bool operator==(const LoopKey&, const LoopKey&) = default;
};

// Which part of its sound a play plays.
struct PlayRange {
    double start_seconds = 0.0;
    bool loop = false;
    // The loop points of the event, which win over those of the sound file.
    std::optional<LoopPoints> points;
    // For a layer of a section of music, the length of the section: each pass
    // has it, and the loop points have no meaning. 0 for a sound event.
    double section_seconds = 0.0;

    [[nodiscard]] bool is_section() const noexcept { return section_seconds > 0.0; }
    [[nodiscard]] LoopKey loop_key() const noexcept {
        return {.points = points, .section_seconds = section_seconds};
    }
};

enum class LoopProblem : std::uint8_t {
    none,
    // The loop start is not before the loop end, or not in the sound.
    bad_points,
    // The loop end is after the end of the sound.
    end_after_sound,
    // The loop is shorter than its source can play.
    too_short,
    // The sound is shorter than the section of music that it is a layer of.
    shorter_than_section,
};

// The loop that a sound plays: the frames from `start` to before `end`, where
// 0 is an end that is not known.
struct ResolvedLoop {
    std::uint64_t start = 0;
    std::uint64_t end = 0;
    LoopProblem problem = LoopProblem::none;
};

// The loop of a sound of `frame_count` frames (0 when they are not known) for
// `points`. Bad points give the whole sound.
[[nodiscard]] constexpr ResolvedLoop resolve_loop(const LoopPoints& points,
                                                  std::uint64_t frame_count,
                                                  std::uint64_t min_frames) noexcept {
    ResolvedLoop loop{.start = points.start, .end = points.end};
    if (frame_count > 0 && (loop.end == 0 || loop.end > frame_count)) {
        loop.problem = loop.end > frame_count ? LoopProblem::end_after_sound : LoopProblem::none;
        loop.end = frame_count;
    }
    const bool whole = loop.start == 0 && loop.end == frame_count;
    if (loop.end > 0 && !whole) {
        if (loop.start >= loop.end) {
            return {.start = 0, .end = frame_count, .problem = LoopProblem::bad_points};
        }
        if (loop.end - loop.start < min_frames) {
            return {.start = 0, .end = frame_count, .problem = LoopProblem::too_short};
        }
    }
    return loop;
}

// The text of a warning about `problem` that starts with "<the sound> has ".
[[nodiscard]] constexpr std::string_view loop_problem_text(LoopProblem problem) noexcept {
    switch (problem) {
    case LoopProblem::bad_points:
        return "a loop start that is not before its loop end or its last frame; the whole sound "
               "loops";
    case LoopProblem::end_after_sound:
        return "a loop end after its last frame; the loop ends at the last frame";
    case LoopProblem::too_short:
        return "a loop that is too short for a sound that decodes while it plays; the whole sound "
               "loops (the load mode 'decoded' takes each loop)";
    case LoopProblem::shorter_than_section:
        return "fewer frames than the bars of its section; the rest of the section is silent";
    case LoopProblem::none:
        break;
    }
    return {};
}

// The shortest loops of sounds that decode while they play, in seconds. Each
// jump of a file in memory costs a few packets, and each pass of a stream at
// least one block.
constexpr double min_memory_loop_seconds = 0.01;
constexpr double min_stream_loop_seconds = 0.25;

[[nodiscard]] inline std::uint64_t min_loop_frames(double seconds,
                                                   std::uint32_t sample_rate) noexcept {
    return static_cast<std::uint64_t>(std::ceil(seconds * sample_rate));
}

// The frame nearest to `seconds`, 0 or more. A position after all sounds
// gives a frame after all sounds.
[[nodiscard]] inline std::uint64_t frame_at(double seconds, std::uint32_t sample_rate) noexcept {
    // Each whole number up to here is a double.
    constexpr auto largest = static_cast<double>(std::uint64_t{1} << 53U);
    return static_cast<std::uint64_t>(
        std::llround(std::min(seconds * static_cast<double>(sample_rate), largest)));
}

} // namespace rakit::audio
