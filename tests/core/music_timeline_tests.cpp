// Tests of the music timeline module: the sections that start in, the frames of
// the changes out.
#include "core/music_settings.hpp"
#include "core/music_timeline.hpp"
#include "rakit_test.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

using rakit::audio::ChangeAt;
using rakit::audio::MusicTimeline;
using rakit::audio::NextChange;
using rakit::audio::SectionChange;
using rakit::audio::SectionStart;

namespace {

constexpr std::uint64_t one = std::uint64_t{1} << 32U;

// A section of 2 bars with 4 beats of 24000 frames.
SectionStart section(std::uint32_t group, ChangeAt change_at = ChangeAt::bar) {
    return SectionStart{
        .group = group,
        .step = one,
        .sample_rate = 48000,
        .bars = 2,
        .beats_per_bar = 4,
        .bpm = 120.0,
        .change_at = change_at,
        .fade_out_frames = 100 * group,
    };
}
constexpr std::uint64_t beat = 24000;
constexpr std::uint64_t bar = 4 * beat;

// A timeline where `first` plays for `frames` frames.
MusicTimeline playing(const SectionStart& first, std::uint64_t frames) {
    MusicTimeline timeline;
    timeline.wait_for(first);
    static_cast<void>(timeline.change(false));
    for (; frames > 256; frames -= 256) {
        timeline.advance(256);
    }
    timeline.advance(static_cast<std::uint32_t>(frames));
    return timeline;
}

// The frames up to the change to a section with `change_at`, after `frames`
// frames of the section before it.
std::uint64_t frames_to(ChangeAt change_at, std::uint64_t frames) {
    MusicTimeline timeline = playing(section(1), frames);
    timeline.wait_for(section(2, change_at));
    return timeline.next_change().frames;
}

// The frames at which each of `lines` changes comes, for a section that starts
// `change_at` after itself again and again.
std::vector<std::uint64_t> change_frames(SectionStart start, std::size_t lines) {
    MusicTimeline timeline;
    timeline.wait_for(start);
    static_cast<void>(timeline.change(false));
    std::vector<std::uint64_t> frames;
    std::uint64_t now = 0;
    while (frames.size() < lines) {
        ++start.group;
        timeline.wait_for(start);
        const NextChange next = timeline.next_change();
        now += next.frames;
        for (std::uint64_t left = next.frames; left > 0;) {
            const auto part = static_cast<std::uint32_t>(left < 256 ? left : 256);
            timeline.advance(part);
            left -= part;
        }
        static_cast<void>(timeline.change(next.at_end));
        frames.push_back(now);
    }
    return frames;
}

// A section with 1 beat of 19894.7 frames of 44100 frames per second, for an
// output of 48000: a pass has 19894 frames, or 21653.33 output frames.
SectionStart section_44k(std::uint32_t group) {
    SectionStart start = section(group, ChangeAt::end);
    start.sample_rate = 44100;
    start.step = one * 44100 / 48000;
    start.bars = 1;
    start.beats_per_bar = 1;
    start.bpm = 133.0;
    return start;
}

} // namespace

TEST_CASE("the timeline has no change with no section or with one that plays on") {
    const MusicTimeline empty;
    CHECK(empty.next_change().frames == NextChange::never);
    CHECK(empty.playing() == 0);
    CHECK(playing(section(1), 100).next_change().frames == NextChange::never);
    CHECK(playing(section(1), 100).playing() == 1);
}

TEST_CASE("the first section starts at once, whatever its change_at") {
    for (const ChangeAt change_at : {ChangeAt::bar, ChangeAt::beat, ChangeAt::end, ChangeAt::now}) {
        MusicTimeline timeline;
        timeline.wait_for(section(1, change_at));
        CHECK(timeline.waiting() == 1);
        CHECK(timeline.next_change().frames == 0);
        CHECK(!timeline.next_change().at_end);
        const SectionChange change = timeline.change(false);
        CHECK(change.old_group == 0);
        CHECK(change.new_group == 1);
        CHECK(change.position == 0);
        CHECK(timeline.playing() == 1);
        CHECK(timeline.waiting() == 0);
    }
}

TEST_CASE("a section waits for the next line of its change_at") {
    CHECK(frames_to(ChangeAt::now, 1000) == 0);
    CHECK(frames_to(ChangeAt::beat, 1000) == beat - 1000);
    CHECK(frames_to(ChangeAt::beat, beat + 1) == beat - 1);
    CHECK(frames_to(ChangeAt::bar, 1000) == bar - 1000);
    CHECK(frames_to(ChangeAt::bar, bar + 1000) == bar - 1000);
    CHECK(frames_to(ChangeAt::end, 1000) == (2 * bar) - 1000);
    // In a later pass.
    CHECK(frames_to(ChangeAt::beat, (6 * bar) + 1000) == beat - 1000);
    CHECK(frames_to(ChangeAt::end, (6 * bar) + 1000) == (2 * bar) - 1000);
}

TEST_CASE("a section that comes on a line starts at once, and one for the end waits for it") {
    CHECK(frames_to(ChangeAt::beat, beat) == 0);
    CHECK(frames_to(ChangeAt::bar, bar) == 0);
    CHECK(frames_to(ChangeAt::bar, 2 * bar) == 0);
    CHECK(frames_to(ChangeAt::end, 2 * bar) == 2 * bar);
}

TEST_CASE("a section that comes a part of a frame after a line starts at once") {
    // 3 output frames are 2 frames of the file.
    SectionStart first = section(1);
    first.step = one * 2 / 3;
    MusicTimeline timeline = playing(first, (beat * 3 / 2) + 1);
    timeline.wait_for(section(2, ChangeAt::beat));
    CHECK(timeline.next_change().frames == 0);
}

TEST_CASE("a change on the last line of a section leaves it at its end") {
    for (const ChangeAt change_at : {ChangeAt::bar, ChangeAt::beat, ChangeAt::end}) {
        MusicTimeline timeline = playing(section(1), (2 * bar) - 100);
        timeline.wait_for(section(2, change_at));
        CHECK(timeline.next_change().frames == 100);
        CHECK(timeline.next_change().at_end);
        timeline.advance(100);
        const SectionChange change = timeline.change(true);
        CHECK(change.old_group == 1);
        CHECK(change.new_group == 2);
        CHECK(change.at_end);
    }
    MusicTimeline timeline = playing(section(1), bar - 100);
    timeline.wait_for(section(2));
    CHECK(!timeline.next_change().at_end);
    timeline.advance(100);
    const SectionChange change = timeline.change(false);
    CHECK(!change.at_end);
    // The one of the section that the music leaves.
    CHECK(change.fade_out_frames == 100);
}

TEST_CASE("the last section that waits wins, and a cancel is only for one that waits") {
    MusicTimeline timeline = playing(section(1), 100);
    timeline.wait_for(section(2));
    timeline.wait_for(section(3, ChangeAt::beat));
    CHECK(timeline.waiting() == 3);
    CHECK(timeline.next_change().frames == beat - 100);
    CHECK(!timeline.cancel(2));
    CHECK(timeline.waiting() == 3);
    CHECK(timeline.cancel(3));
    CHECK(timeline.waiting() == 0);
    CHECK(timeline.next_change().frames == NextChange::never);
    CHECK(!timeline.cancel(1));
    CHECK(!timeline.cancel(0));
    CHECK(timeline.playing() == 1);
}

TEST_CASE("a section that plays once ends the music, or gives way to the one that waits") {
    SectionStart once = section(1);
    once.plays_once = true;
    MusicTimeline timeline = playing(once, 1000);
    CHECK(timeline.next_change().frames == (2 * bar) - 1000);
    CHECK(timeline.next_change().at_end);
    timeline.wait_for(section(2));
    CHECK(timeline.next_change().frames == bar - 1000);
    CHECK(timeline.cancel(2));

    const SectionChange change = playing(once, 2 * bar).change(true);
    CHECK(change.old_group == 1);
    CHECK(change.new_group == 0);
}

TEST_CASE("a section that waits starts at once when the music stops") {
    MusicTimeline timeline = playing(section(1), 1000);
    timeline.wait_for(section(2));
    timeline.stop();
    CHECK(timeline.playing() == 0);
    CHECK(timeline.next_change().frames == 0);
    CHECK(timeline.change(false).old_group == 0);
}

TEST_CASE("the lines are whole frames of the sound files, with no drift over the passes") {
    // 60 / 170 seconds are 16941.18 frames: 2 bars have 135529.4.
    SectionStart start = section(1, ChangeAt::beat);
    start.bpm = 170.0;
    std::uint64_t before = 0;
    for (const std::uint64_t line : {16941U, 33882U, 50823U, 67764U, 84705U, 101647U, 118588U}) {
        // One frame after the line before it, and in a later pass.
        for (const std::uint64_t passes : {0U, 100U}) {
            MusicTimeline timeline = playing(start, (passes * 135529) + before + 1);
            timeline.wait_for(section(2, ChangeAt::beat));
            CHECK(timeline.next_change().frames == line - before - 1);
            CHECK(!timeline.next_change().at_end);
        }
        before = line;
    }
    // Beat 7 is at 118588.2, and beat 8 is the end of the pass.
    MusicTimeline late = playing(start, 118588 + 1);
    late.wait_for(section(3, ChangeAt::beat));
    CHECK(late.next_change().frames == 135529 - 118589);
    CHECK(late.next_change().at_end);
}

TEST_CASE("sections with another sample rate than the output follow each other with no drift") {
    const std::vector<std::uint64_t> frames = change_frames(section_44k(1), 1000);
    for (std::size_t line = 0; line < frames.size(); ++line) {
        const double wanted = static_cast<double>(line + 1) * 19894.0 * 48000.0 / 44100.0;
        const auto got = static_cast<double>(frames[line]);
        CHECK(got >= wanted - 0.001);
        CHECK(got < wanted + 1.001);
    }
}

TEST_CASE("a new section starts at the part of a frame that its line has") {
    SectionStart start = section(1);
    start.sample_rate = 44100;
    start.step = one * 44100 / 48000;
    start.bars = 1;
    start.beats_per_bar = 1;
    start.bpm = 133.0;
    MusicTimeline timeline = playing(start, 0);
    SectionStart next = section(2, ChangeAt::end);
    next.sample_rate = 96000;
    next.step = 2 * one;
    timeline.wait_for(next);
    const std::uint64_t frames = timeline.next_change().frames;
    CHECK(frames == 21654);
    for (std::uint64_t frame = 0; frame < frames; ++frame) {
        timeline.advance(1);
    }
    const SectionChange change = timeline.change(true);
    // The line is 0.67 output frames before the change: 1.33 frames of the new
    // files.
    const double position = static_cast<double>(change.position) / static_cast<double>(one);
    CHECK(position > 1.332);
    CHECK(position < 1.334);
}

TEST_CASE("a change that does not wait for a line starts at the first frame") {
    MusicTimeline timeline = playing(section(1), 1000);
    timeline.wait_for(section(2));
    CHECK(timeline.change(false).position == 0);
}
