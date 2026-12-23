#include "core/beat_clock.hpp"

#include "core/debug_data.hpp"
#include "core/music_timeline.hpp"
#include "core/resampler.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio {
namespace {

// The words of a span and what they hold.
constexpr std::size_t first_word = 0;
constexpr std::size_t anchor_word = 1;
constexpr std::size_t position_word = 2;
constexpr std::size_t group_word = 3;
constexpr std::size_t section_word = 4;
constexpr std::size_t bars_word = 5;
constexpr std::size_t bpm_word = 6;
constexpr std::size_t step_word = 7;

// Two values of 32 bits in one word.
constexpr unsigned half_bits = 32;
constexpr std::uint64_t pack(std::uint32_t high, std::uint32_t low) noexcept {
    return (std::uint64_t{high} << half_bits) | low;
}
constexpr std::uint32_t high_half(std::uint64_t word) noexcept {
    return static_cast<std::uint32_t>(word >> half_bits);
}
constexpr std::uint32_t low_half(std::uint64_t word) noexcept {
    return static_cast<std::uint32_t>(word);
}

// `later` - `earlier`, which can be less than 0.
double difference(std::uint64_t later, std::uint64_t earlier) noexcept {
    return static_cast<double>(static_cast<std::int64_t>(later - earlier));
}

// The frames of the sound files that a section moves on in one output frame.
double frames_per_step(std::uint64_t step) noexcept {
    return static_cast<double>(step) /
           static_cast<double>(std::uint64_t{1} << position_fraction_bits);
}

// Sets the bar, the beat and the time to it for the place `position` in a pass
// of `section`.
void set_beat(HeardBeat& heard, const SectionStart& section, double position) noexcept {
    const std::uint32_t beat = line_before(section, 1, static_cast<std::uint64_t>(position));
    const auto start = static_cast<double>(frame_of_beat(section, beat));
    const auto end = static_cast<double>(frame_of_beat(section, beat + 1));
    const double after = position - start;
    const double before = end - position;
    heard.bar = (beat / section.beats_per_bar) + 1;
    heard.beat = (beat % section.beats_per_bar) + 1;
    heard.beats_per_bar = section.beats_per_bar;
    heard.beat_fraction = after / (end - start);
    heard.seconds_from_beat =
        (after <= before ? after : -before) / static_cast<double>(section.sample_rate);
    heard.bpm = section.bpm;
}

} // namespace

void BeatClock::start_call(std::uint32_t frames) noexcept {
    if (!has_clock() || frames == 0) {
        return;
    }
    const std::uint64_t now = clock_.now(clock_.user_data);
    // A host can split the frames that the device needs into some calls, one
    // right after the other. Only the first of them tells the time.
    constexpr double split_part = 1.0 / 8.0;
    const double passed = difference(now, call_time_) / nanoseconds_per_second * sample_rate_;
    const bool is_split = calls_ > 0 && passed < static_cast<double>(call_frames_) * split_part;
    call_time_ = now;
    call_frames_ = frames;
    if (is_split) {
        return;
    }
    // The device asks for the frames a little early or late, so each call moves
    // the line only a small part of the way. The first calls move it to their
    // average. The slope is the sample rate: the clocks of real devices are
    // much closer to it than some calls can measure.
    constexpr double slow_calls = 256.0;
    constexpr double slow_seconds = 2.6;
    constexpr std::uint32_t most_calls = 1U << 16U;
    // After a break of the device, the calls before it tell nothing.
    constexpr double break_seconds = 0.05;
    const double line_frames = difference(next_frame_, line_.frame);
    const double line_seconds = difference(now, line_.time) / nanoseconds_per_second;
    const double offset = line_.offset + (line_seconds * sample_rate_) - line_frames;
    if (calls_ == 0 || std::abs(offset) > break_seconds * sample_rate_) {
        calls_ = 1;
        line_.offset = 0.0;
    } else {
        calls_ = std::min(calls_ + 1, most_calls);
        const double slow_part =
            std::min(1.0 / slow_calls, line_frames / (slow_seconds * sample_rate_));
        line_.offset = offset * (1.0 - std::max(1.0 / static_cast<double>(calls_), slow_part));
    }
    line_.time = now;
    line_.frame = next_frame_;
}

void BeatClock::play(const MusicTimeline& music, std::uint32_t frames,
                     std::uint32_t music_frames) noexcept {
    if (!has_clock()) {
        return;
    }
    if (music_frames > 0) {
        record(music, 0, true);
    }
    if (music_frames < frames) {
        record(music, music_frames, false);
    }
    next_frame_ += frames;
}

void BeatClock::record(const MusicTimeline& music, std::uint32_t after, bool moves) noexcept {
    const SectionStart& section = music.section();
    if (spans_made_ == 0 || newest().section.group != section.group || newest().moves != moves) {
        ++spans_made_;
        newest().first = next_frame_ + after;
    }
    Span& span = newest();
    span.anchor = next_frame_ + after;
    span.position = music.position() + (static_cast<double>(after) * frames_per_step(section.step));
    span.moves = moves;
    span.section = section;
}

void BeatClock::finish_call(std::uint32_t delay_frames) noexcept {
    if (!has_clock() || spans_made_ == 0) {
        return;
    }
    published_.begin_write();
    published_.write(time_word, line_.time);
    published_.write(frame_word, line_.frame);
    published_.write(offset_word, std::bit_cast<std::uint64_t>(line_.offset -
                                                               static_cast<double>(delay_frames)));
    published_.write(count_word, spans_made_);
    const std::uint64_t oldest = spans_made_ - std::min<std::uint64_t>(spans_made_, span_count);
    for (std::uint64_t number = std::max(first_changed_, oldest); number < spans_made_; ++number) {
        write_span(number);
    }
    published_.end_write();
    first_changed_ = spans_made_ - 1;
}

void BeatClock::write_span(std::uint64_t number) noexcept {
    const std::size_t index = number % span_count;
    const Span& span = spans_.at(index);
    const SectionStart& section = span.section;
    const std::size_t word = line_words + (index * span_words);
    published_.write(word + first_word, span.first);
    published_.write(word + anchor_word, span.anchor);
    published_.write(word + position_word, std::bit_cast<std::uint64_t>(span.position));
    published_.write(word + group_word, pack(section.group, section.sample_rate));
    published_.write(word + section_word, section.section);
    published_.write(word + bars_word,
                     pack(section.bars, (section.beats_per_bar << 1U) | (span.moves ? 1U : 0U)));
    published_.write(word + bpm_word, std::bit_cast<std::uint64_t>(section.bpm));
    published_.write(word + step_word, section.step);
}

BeatClock::Span BeatClock::read_span(std::span<const std::uint64_t> words,
                                     std::uint64_t number) noexcept {
    const std::span<const std::uint64_t> span =
        words.subspan(line_words + ((number % span_count) * span_words), span_words);
    SectionStart section;
    section.group = high_half(span[group_word]);
    section.sample_rate = low_half(span[group_word]);
    section.section = low_half(span[section_word]);
    section.bars = high_half(span[bars_word]);
    section.beats_per_bar = low_half(span[bars_word]) >> 1U;
    section.bpm = std::bit_cast<double>(span[bpm_word]);
    section.step = span[step_word];
    return {
        .first = span[first_word],
        .anchor = span[anchor_word],
        .position = std::bit_cast<double>(span[position_word]),
        .moves = (span[bars_word] & 1U) != 0,
        .section = section,
    };
}

HeardBeat BeatClock::beat_at(std::uint64_t time, double delay_seconds) const noexcept {
    std::array<std::uint64_t, word_count> words{};
    published_.read(0, words);
    const std::uint64_t made = words[count_word];
    if (made == 0) {
        return {};
    }
    // The frame that the player hears, counted from the one of the line.
    const std::uint64_t line_frame = words[frame_word];
    const double seconds =
        (difference(time, words[time_word]) / nanoseconds_per_second) - delay_seconds;
    const double frame = std::bit_cast<double>(words[offset_word]) + (seconds * sample_rate_);

    const std::uint64_t oldest = made - std::min<std::uint64_t>(made, span_count);
    // The spans up to the one that the player hears.
    std::uint64_t heard_spans = made;
    while (heard_spans > oldest &&
           difference(read_span(words, heard_spans - 1).first, line_frame) > frame) {
        --heard_spans;
    }
    // A time before all spans that are left counts as the first of them.
    heard_spans = std::max(heard_spans, oldest + (oldest > 0 ? 1U : 0U));
    const Span span = heard_spans == 0 ? Span() : read_span(words, heard_spans - 1);
    const SectionStart& section = span.section;

    HeardBeat heard{.plays = span.moves, .section = section.section};
    for (std::uint64_t number = oldest; number < made; ++number) {
        const SectionStart other = read_span(words, number).section;
        if (other.group == 0) {
            continue;
        }
        heard.last_group = other.group;
        if (number >= heard_spans && other.group != section.group && heard.next_section == 0) {
            heard.next_section = other.section;
        }
    }
    if (section.group == 0) {
        return heard;
    }
    double position = span.position;
    if (span.moves) {
        position += (frame - difference(span.anchor, line_frame)) * frames_per_step(section.step);
    }
    // The place counts in passes from its span on, and can be before it.
    const auto pass =
        static_cast<double>(frame_of_beat(section, section.bars * section.beats_per_bar));
    position -= std::floor(position / pass) * pass;
    set_beat(heard, section, std::clamp(position, 0.0, pass));
    return heard;
}

} // namespace rakit::audio
