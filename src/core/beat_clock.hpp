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
    // The words before those of the spans: the line, and the count of all
    // spans.
    static constexpr std::size_t time_word = 0;
    static constexpr std::size_t frame_word = 1;
    static constexpr std::size_t offset_word = 2;
    static constexpr std::size_t count_word = 3;
    static constexpr std::size_t line_words = 4;
    static constexpr std::size_t word_count = line_words + (span_count * span_words);

    // The straight line from the clock to the output frames: at `time`, the
    // host asks for the frame `frame` + `offset`.
    struct Line {
        std::uint64_t time = 0;
        std::uint64_t frame = 0;
        double offset = 0.0;
    };

    [[nodiscard]] Span& newest() noexcept { return spans_.at((spans_made_ - 1) % span_count); }
    // Goes on with the newest span `after` frames after the next output frame, or
    // starts a new one there.
    void record(const MusicTimeline& music, std::uint32_t after, bool moves) noexcept;
    // The words of a span for the game thread.
    void write_span(std::uint64_t number) noexcept;
    // The span with the number `number` in `words`, which published_ gave.
    [[nodiscard]] static Span read_span(std::span<const std::uint64_t> words,
                                        std::uint64_t number) noexcept;

    rkau_clock clock_;
    double sample_rate_;
    // Audio thread. The next output frame, the line, and the render calls that
    // it has.
    std::uint64_t next_frame_ = 0;
    Line line_;
    std::uint32_t calls_ = 0;
    // The last render call.
    std::uint64_t call_time_ = 0;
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
