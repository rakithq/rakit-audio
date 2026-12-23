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
#include <limits>
#include <span>

namespace rakit::audio {
namespace {

// The words of a line and what they hold.
constexpr std::size_t line_first_word = 0;
constexpr std::size_t line_time_word = 1;
constexpr std::size_t line_frame_word = 2;
constexpr std::size_t line_offset_word = 3;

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

// The number of the oldest of `made` values that a ring of `count` still has.
constexpr std::uint64_t oldest_of(std::uint64_t made, std::uint64_t count) noexcept {
    return made - std::min(made, count);
}

// Sets the bar, the beat and the time to it for the place `position` in a pass
// of `section`.
void set_beat(HeardBeat& heard, const SectionStart& section, double position) noexcept {
    const std::uint32_t beat =
        line_before(section, quarters_per_beat, static_cast<std::uint64_t>(position));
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
    // right after the other. Only the first of them tells the time. When a
    // render needs all the time that its frames play, each call tells it.
    constexpr double split_part = 1.0 / 32.0;
    const auto call_frames = static_cast<double>(call_frames_);
    const bool is_split = lines_made_ > 0 &&
                          frames_between(call_end_, now) < call_frames * split_part &&
                          frames_between(call_start_, now) < call_frames;
    call_start_ = now;
    call_frames_ = frames;
    if (is_split) {
        return;
    }
    if (lines_made_ == 0) {
        add_line({.first = next_frame_, .time = now, .frame = next_frame_, .offset = 0.0}, 1);
        return;
    }
    const Line& line = newest_line();
    const double offset =
        line.offset + frames_between(line.time, now) - difference(next_frame_, line.frame);
    // A call that is this far from the line is not early or late by chance.
    constexpr double far_seconds = 0.05;
    if (std::abs(offset) > far_seconds * sample_rate_) {
        take_far_call(now, offset);
    } else {
        is_far_ = false;
        move_line(now, offset);
    }
}

double BeatClock::frames_between(std::uint64_t start, std::uint64_t end) const noexcept {
    return difference(end, start) / nanoseconds_per_second * sample_rate_;
}

void BeatClock::take_far_call(std::uint64_t time, double offset) noexcept {
    // After one late call, the device can have enough frames for its time. Then
    // the next calls come faster, and get near the line again: that is no break.
    constexpr double part = 0.25;
    const double call_part = part * static_cast<double>(call_frames_);
    const bool stays = is_far_ && (offset < 0.0) == (far_offset_ < 0.0) &&
                       std::abs(offset) > std::abs(far_offset_) - call_part;
    if (!is_far_) {
        far_frame_ = next_frame_;
    }
    is_far_ = true;
    if (!stays) {
        far_offset_ = offset;
        return;
    }
    // The new line goes through the middle of the last two calls.
    constexpr std::uint32_t line_calls = 2;
    add_line(
        {
            .first = far_frame_,
            .time = time,
            .frame = next_frame_,
            .offset = (offset - far_offset_) / line_calls,
        },
        line_calls);
}

void BeatClock::move_line(std::uint64_t time, double offset) noexcept {
    if (finds_shift(offset)) {
        const Line shifted{
            .first = shift_.first,
            .time = time,
            .frame = next_frame_,
            .offset = offset - (shift_.sum / static_cast<double>(shift_.calls)),
        };
        newest_line() = shift_.old_line;
        add_line(shifted, shift_.calls);
        return;
    }
    // The device asks for the frames a little early or late, so each call moves
    // the line only a small part of the way. The first calls move it to their
    // average. The slope is the sample rate: the clocks of real devices are
    // much closer to it than some calls can measure.
    constexpr double slow_calls = 128.0;
    constexpr double slow_seconds = 2.6;
    constexpr std::uint32_t most_calls = 1U << 16U;
    Line& line = newest_line();
    line_calls_ = std::min(line_calls_ + 1, most_calls);
    const double slow_part = std::min(1.0 / slow_calls, difference(next_frame_, line.frame) /
                                                            (slow_seconds * sample_rate_));
    const double moved = offset * std::max(1.0 / static_cast<double>(line_calls_), slow_part);
    line.time = time;
    line.frame = next_frame_;
    line.offset = offset - moved;
    shift_.sum -= moved * static_cast<double>(shift_.calls);
    checked_offset_ -= moved;
}

// After a short break of the device, the line needs seconds for the new times.
// So this finds the call after the break: a sum of the distances from the line,
// less what chance adds to it, stays near 0 without a break and grows after one.
bool BeatClock::finds_shift(double offset) noexcept {
    // One late call makes small calls after it late too, so only one of them
    // counts.
    constexpr double check_seconds = 0.01;
    if (difference(next_frame_, checked_frame_) < check_seconds * sample_rate_) {
        return false;
    }
    constexpr std::uint32_t jitter_calls = 64;
    constexpr std::uint32_t distance_calls = 1024;
    const double last_jitter = jitter_;
    const double last_distance = distance_;
    checked_calls_ = std::min(checked_calls_ + 1, distance_calls);
    jitter_ += (std::abs(offset - checked_offset_) - jitter_) /
               static_cast<double>(std::min(checked_calls_, jitter_calls));
    distance_ += (std::abs(offset) - distance_) / static_cast<double>(checked_calls_);
    checked_frame_ = next_frame_;
    checked_offset_ = offset;

    // The tests of the module play some hours with these values.
    constexpr double least_seconds = 0.001;
    constexpr double sure_part = 9.0;
    constexpr double far_part = 2.0;
    constexpr double most_part = 2.0;
    constexpr std::uint32_t enough_calls = 16;
    const double by_chance = std::max(jitter_, least_seconds * sample_rate_);
    const bool is_other_side = (offset < 0.0) != (shift_.sum < 0.0);
    // One call that is very late does not count more than some others.
    const double most_score = most_part * by_chance;
    const double distance = is_other_side ? -std::abs(offset) : std::abs(offset);
    shift_.score += std::clamp(distance - by_chance, -most_score, most_score);
    if (shift_.calls == 0 || shift_.score <= 0.0) {
        shift_ = Shift();
        if (std::abs(offset) <= by_chance) {
            return false;
        }
        shift_.first = next_frame_;
        shift_.old_line = newest_line();
        shift_.jitter = last_jitter;
        shift_.distance = last_distance;
        shift_.score = std::min(std::abs(offset) - by_chance, most_score);
    }
    ++shift_.calls;
    shift_.sum += offset;
    const double average = std::abs(shift_.sum) / static_cast<double>(shift_.calls);
    if (shift_.calls < enough_calls || shift_.score <= sure_part * jitter_ ||
        average <= far_part * shift_.distance) {
        return false;
    }
    // The distances from the old line tell nothing about chance. But a line that
    // goes back soon follows a slow wave, and must not do that again.
    constexpr double soon_seconds = 5.0;
    const bool goes_back = shift_.sum * last_shift_ < 0.0 &&
                           difference(next_frame_, last_shift_frame_) < soon_seconds * sample_rate_;
    jitter_ = shift_.jitter;
    distance_ = goes_back ? average : shift_.distance;
    last_shift_ = shift_.sum;
    last_shift_frame_ = next_frame_;
    return true;
}

void BeatClock::add_line(const Line& line, std::uint32_t calls) noexcept {
    ++lines_made_;
    newest_line() = line;
    line_calls_ = calls;
    shift_ = Shift();
    is_far_ = false;
    checked_frame_ = line.frame;
    checked_offset_ = line.offset;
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
    if (!has_clock()) {
        return;
    }
    call_end_ = clock_.now(clock_.user_data);
    if (spans_made_ == 0) {
        return;
    }
    published_.begin_write();
    published_.write(lines_word, lines_made_);
    published_.write(spans_word, spans_made_);
    // The delay can change for all lines.
    for (std::uint64_t number = oldest_of(lines_made_, line_count); number < lines_made_;
         ++number) {
        write_line(number, delay_frames);
    }
    for (std::uint64_t number = std::max(first_changed_, oldest_of(spans_made_, span_count));
         number < spans_made_; ++number) {
        write_span(number);
    }
    published_.end_write();
    first_changed_ = spans_made_ - 1;
}

void BeatClock::write_line(std::uint64_t number, std::uint32_t delay_frames) noexcept {
    const std::size_t index = number % line_count;
    const Line& line = lines_.at(index);
    const std::size_t word = lines_start + (index * line_words);
    published_.write(word + line_first_word, line.first);
    published_.write(word + line_time_word, line.time);
    published_.write(word + line_frame_word, line.frame);
    published_.write(word + line_offset_word,
                     std::bit_cast<std::uint64_t>(line.offset - static_cast<double>(delay_frames)));
}

BeatClock::Line BeatClock::read_line(std::span<const std::uint64_t> words,
                                     std::uint64_t number) noexcept {
    const std::span<const std::uint64_t> line =
        words.subspan(lines_start + ((number % line_count) * line_words), line_words);
    return {
        .first = line[line_first_word],
        .time = line[line_time_word],
        .frame = line[line_frame_word],
        .offset = std::bit_cast<double>(line[line_offset_word]),
    };
}

void BeatClock::write_span(std::uint64_t number) noexcept {
    const std::size_t index = number % span_count;
    const Span& span = spans_.at(index);
    const SectionStart& section = span.section;
    const std::size_t word = spans_start + (index * span_words);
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
        words.subspan(spans_start + ((number % span_count) * span_words), span_words);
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

double BeatClock::heard_frame(std::span<const std::uint64_t> words, std::uint64_t base_frame,
                              std::uint64_t time, double delay_seconds) const noexcept {
    const std::uint64_t made = words[lines_word];
    const std::uint64_t oldest = oldest_of(made, line_count);
    double frame = 0.0;
    double end = std::numeric_limits<double>::infinity();
    for (std::uint64_t number = made; number > oldest; --number) {
        const Line line = read_line(words, number - 1);
        const double seconds =
            (difference(time, line.time) / nanoseconds_per_second) - delay_seconds;
        // In a break, the player waits for the first frame of the next line.
        frame = std::min(
            difference(line.frame, base_frame) + line.offset + (seconds * sample_rate_), end);
        end = difference(line.first, base_frame);
        if (frame >= end) {
            break;
        }
    }
    return frame;
}

HeardBeat BeatClock::beat_at(std::uint64_t time, double delay_seconds) const noexcept {
    std::array<std::uint64_t, word_count> words{};
    published_.read(0, words);
    const std::uint64_t made = words[spans_word];
    if (made == 0) {
        return {};
    }
    // All frames count from a near one, so that they are exact as numbers with a
    // fraction.
    const std::uint64_t base_frame = read_line(words, words[lines_word] - 1).frame;
    const double frame = heard_frame(words, base_frame, time, delay_seconds);

    const std::uint64_t oldest = oldest_of(made, span_count);
    // The spans up to the one that the player hears.
    std::uint64_t heard_spans = made;
    while (heard_spans > oldest &&
           difference(read_span(words, heard_spans - 1).first, base_frame) > frame) {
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
        position += (frame - difference(span.anchor, base_frame)) * frames_per_step(section.step);
    }
    // The place counts in passes from its span on, and can be before it.
    const auto pass =
        static_cast<double>(frame_of_beat(section, section.bars * section.beats_per_bar));
    position -= std::floor(position / pass) * pass;
    set_beat(heard, section, std::clamp(position, 0.0, pass));
    return heard;
}

} // namespace rakit::audio
