// The beat that the player hears at a time of the clock of the host
// (docs/adr/0027-interactive-music.md).
#pragma once

#include "core/music_timeline.hpp"
#include "core/published_words.hpp"
#include "rakit_audio.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio {

// The place in the music that the player hears.
struct HeardBeat {
    // False with no music, and while the music is paused.
    bool plays = false;
    // The id of the section, or 0 with no music: then the bar, the beat and all
    // values after them are 0 too.
    std::uint32_t section = 0;
    // The next section that the mixer started already, or 0.
    std::uint32_t next_section = 0;
    // The play that the mixer started last (SectionStart::group), or 0.
    std::uint32_t last_group = 0;
    // The bar and the beat in it, from 1.
    std::uint32_t bar = 0;
    std::uint32_t beat = 0;
    std::uint32_t beats_per_bar = 0;
    // The part of the beat that is over, from 0 to less than 1.
    double beat_fraction = 0.0;
    // The time since the nearest beat, less than 0 before it.
    double seconds_from_beat = 0.0;
    double bpm = 0.0;
};

// Keeps which place of the music each output frame has, and at which time the
// host asked for it. The audio thread writes it in each render call, and the
// game thread reads it. With no clock, it does nothing.
class BeatClock {
  public:
    BeatClock(const rkau_clock& clock, std::uint32_t sample_rate) noexcept
        : clock_(clock), sample_rate_(static_cast<double>(sample_rate)),
          published_(words_, last_read_) {}
    ~BeatClock() = default;
    // The published words point to a member.
    BeatClock(const BeatClock&) = delete;
    BeatClock& operator=(const BeatClock&) = delete;
    BeatClock(BeatClock&&) = delete;
    BeatClock& operator=(BeatClock&&) = delete;

    [[nodiscard]] bool has_clock() const noexcept { return clock_.now != nullptr; }

    // Audio thread: the start of a render call of `frames` frames, 1 or more.
    void start_call(std::uint32_t frames) noexcept;
    // Audio thread: the next `frames` output frames. `music` is at its place at
    // the first of them, and moves on for `music_frames` of them: fewer when it
    // pauses.
    void play(const MusicTimeline& music, std::uint32_t frames,
              std::uint32_t music_frames) noexcept;
    // Audio thread: the end of a render call. Gives its values to the game
    // thread. The output comes `delay_frames` frames after the mix.
    void finish_call(std::uint32_t delay_frames) noexcept;

    // Game thread: the place that the player hears at `time` of the clock, when
    // a frame reaches the ear `delay_seconds` after the host asks for it.
    [[nodiscard]] HeardBeat beat_at(std::uint64_t time, double delay_seconds) const noexcept;

  private:
    // The output frames where one section plays or waits in a pause, or where
    // no music plays.
    struct Span {
        // Its first output frame.
        std::uint64_t first = 0;
        // An output frame, and the place of the section there: a frame of its
        // sound files.
        std::uint64_t anchor = 0;
        double position = 0.0;
        bool moves = false;
        // Its group is 0 for no music. Only the values for the place and the
        // tempo count.
        SectionStart section;
    };
    // The player hears a frame up to 1 second after its render call. In this
    // time, the music can change some times.
    static constexpr std::size_t span_count = 32;
    static constexpr std::size_t span_words = 8;

    // A straight line from the clock to the output frames: at `time`, the host
    // asks for the frame `frame` + `offset`. After a break of the device, a new
    // line starts, and the frames before it keep the old one.
    struct Line {
        // Its first output frame.
        std::uint64_t first = 0;
        std::uint64_t time = 0;
        std::uint64_t frame = 0;
        double offset = 0.0;
    };
    static constexpr std::size_t line_count = 4;
    static constexpr std::size_t line_words = 4;

    // The words before those of the lines and of the spans: the counts of all
    // lines and of all spans.
    static constexpr std::size_t lines_word = 0;
    static constexpr std::size_t spans_word = 1;
    static constexpr std::size_t count_words = 2;
    static constexpr std::size_t lines_start = count_words;
    static constexpr std::size_t spans_start = lines_start + (line_count * line_words);
    static constexpr std::size_t word_count = spans_start + (span_count * span_words);

    // Render calls in a row that are off the line by about the same time: all
    // later than it tells, or all earlier.
    struct SameSide {
        // The output frame of the first of them, and the line before it.
        std::uint64_t first = 0;
        Line line_before;
        std::uint32_t calls = 0;
        // Their distances from the line, in frames.
        double sum = 0.0;
        double least = 0.0;
        double most = 0.0;

        [[nodiscard]] double average() const noexcept { return sum / static_cast<double>(calls); }
        // The next call, `offset` frames later than the line tells. False when it
        // does not belong to the ones before.
        [[nodiscard]] bool add(double offset) noexcept;
        // The line moved by `frames` frames.
        void move(double frames) noexcept;
    };

    [[nodiscard]] Line& newest_line() noexcept { return lines_.at((lines_made_ - 1) % line_count); }
    [[nodiscard]] Span& newest() noexcept { return spans_.at((spans_made_ - 1) % span_count); }
    // Moves the line for a call at `time` for the next output frame, which is
    // `offset` frames later than the line tells.
    void move_line(std::uint64_t time, double offset) noexcept;
    void add_line(const Line& line, std::uint32_t calls) noexcept;
    // Goes on with the newest span `after` frames after the next output frame, or
    // starts a new one there.
    void record(const MusicTimeline& music, std::uint32_t after, bool moves) noexcept;
    // The words of a line and of a span for the game thread.
    void write_line(std::uint64_t number, std::uint32_t delay_frames) noexcept;
    void write_span(std::uint64_t number) noexcept;
    // The output frame that the player hears at `time`, counted from
    // `base_frame`.
    [[nodiscard]] double heard_frame(std::span<const std::uint64_t> words, std::uint64_t base_frame,
                                     std::uint64_t time, double delay_seconds) const noexcept;
    // The line and the span with the number `number` in `words`, which
    // published_ gave.
    [[nodiscard]] static Line read_line(std::span<const std::uint64_t> words,
                                        std::uint64_t number) noexcept;
    [[nodiscard]] static Span read_span(std::span<const std::uint64_t> words,
                                        std::uint64_t number) noexcept;

    rkau_clock clock_;
    double sample_rate_;
    // Audio thread. The next output frame.
    std::uint64_t next_frame_ = 0;
    // The last lines, in a ring, the count of all lines, and the render calls
    // that the newest one has.
    std::array<Line, line_count> lines_{};
    std::uint64_t lines_made_ = 0;
    std::uint32_t line_calls_ = 0;
    SameSide same_side_;
    // The end of the last render call, and its frames.
    std::uint64_t call_end_ = 0;
    std::uint32_t call_frames_ = 0;
    // The last spans, in a ring, and the count of all spans.
    std::array<Span, span_count> spans_{};
    std::uint64_t spans_made_ = 0;
    // The first span that changed since the last finish_call().
    std::uint64_t first_changed_ = 0;
    std::array<std::atomic<std::uint64_t>, word_count> words_{};
    // Game thread.
    mutable std::array<std::uint64_t, word_count> last_read_{};
    PublishedWords published_;
};

} // namespace rakit::audio
