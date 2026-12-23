#include "core/music_timeline.hpp"

#include "core/music_settings.hpp"
#include "core/resampler.hpp"

#include <algorithm>
#include <cstdint>
#include <utility>

namespace rakit::audio {

std::uint64_t frame_of_beat(const SectionStart& section, std::uint32_t beat) noexcept {
    return section_frames(seconds_of_bars(1, beat, section.bpm), section.sample_rate);
}

std::uint32_t line_before(const SectionStart& section, std::uint32_t beats,
                          std::uint64_t frame) noexcept {
    std::uint32_t first = 0;
    std::uint32_t last = section.bars * section.beats_per_bar / beats;
    while (last - first > 1) {
        const std::uint32_t middle = first + ((last - first) / 2);
        (frame_of_beat(section, middle * beats) <= frame ? first : last) = middle;
    }
    return first;
}

bool MusicTimeline::cancel(std::uint32_t group) noexcept {
    if (group == 0 || waiting_.group != group) {
        return false;
    }
    waiting_ = SectionStart();
    return true;
}

void MusicTimeline::set_leave(std::uint32_t group, std::uint32_t fade_out_frames,
                              bool plays_once) noexcept {
    if (group != 0 && playing_.group == group) {
        playing_.fade_out_frames = fade_out_frames;
        playing_.plays_once = plays_once;
    }
}

std::uint32_t MusicTimeline::beats_between_lines(ChangeAt change_at) const noexcept {
    switch (change_at) {
    case ChangeAt::beat:
        return 1;
    case ChangeAt::bar:
        return playing_.beats_per_bar;
    case ChangeAt::end:
    case ChangeAt::now:
        break;
    }
    return playing_.bars * playing_.beats_per_bar;
}

std::uint64_t MusicTimeline::position_after(std::uint64_t frame) const noexcept {
    // A place far after the frame would not fit.
    constexpr std::uint64_t most = 0xFFFFFFFFU;
    return (std::min(frame_ - frame, most) << position_fraction_bits) | fraction_;
}

NextChange MusicTimeline::next_change() const noexcept {
    if (playing_.group == 0) {
        return {.frames = waiting_.group == 0 ? NextChange::never : 0, .at_end = false};
    }
    if (waiting_.group == 0 && !playing_.plays_once) {
        return {};
    }
    const ChangeAt change_at = waiting_.group == 0 ? ChangeAt::end : waiting_.change_at;
    if (change_at == ChangeAt::now) {
        return {.frames = 0, .at_end = false};
    }
    const std::uint32_t beats = beats_between_lines(change_at);
    const std::uint32_t line = line_before(playing_, beats, frame_);
    // The first output frame at a line or after it is on the line.
    if (change_at != ChangeAt::end &&
        position_after(frame_of_beat(playing_, line * beats)) < playing_.step) {
        return {.frames = 0, .at_end = false};
    }
    const std::uint64_t target = frame_of_beat(playing_, (line + 1) * beats);
    // A longer time than this does not fit, and is much longer than a block.
    constexpr std::uint64_t most = 0x7FFFFFFFU;
    const std::uint64_t distance =
        (std::min(target - frame_, most) << position_fraction_bits) - fraction_;
    return {
        .frames = (distance + playing_.step - 1) / playing_.step,
        .at_end = target == pass_frames_,
    };
}

SectionChange MusicTimeline::change(bool at_end) noexcept {
    const SectionStart next = std::exchange(waiting_, SectionStart());
    SectionChange change{
        .old_group = playing_.group,
        .at_end = at_end,
        .fade_out_frames = playing_.fade_out_frames,
        .new_group = next.group,
        .position = 0,
    };
    if (playing_.group != 0 && next.group != 0) {
        const std::uint32_t beats = beats_between_lines(at_end ? ChangeAt::end : next.change_at);
        // The time since the line, which is less than an output frame when the
        // section waited for it.
        const std::uint64_t late =
            position_after(frame_of_beat(playing_, line_before(playing_, beats, frame_) * beats));
        if (late < playing_.step) {
            change.position = static_cast<std::uint64_t>(static_cast<double>(late) *
                                                         static_cast<double>(next.step) /
                                                         static_cast<double>(playing_.step));
        }
    }
    playing_ = next;
    pass_frames_ = next.group == 0
                       ? 0
                       : section_frames(seconds_of_bars(next.bars, next.beats_per_bar, next.bpm),
                                        next.sample_rate);
    frame_ = change.position >> position_fraction_bits;
    fraction_ = change.position & position_fraction_mask;
    return change;
}

void MusicTimeline::advance(std::uint32_t frames) noexcept {
    if (playing_.group == 0) {
        return;
    }
    const std::uint64_t moved = fraction_ + (playing_.step * frames);
    frame_ += moved >> position_fraction_bits;
    fraction_ = moved & position_fraction_mask;
    if (frame_ >= pass_frames_) {
        frame_ %= pass_frames_;
    }
}

} // namespace rakit::audio
