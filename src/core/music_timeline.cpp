#include "core/music_timeline.hpp"

#include "core/music_settings.hpp"
#include "core/resampler.hpp"

#include <algorithm>
#include <cstdint>
#include <utility>

namespace rakit::audio {

std::uint64_t frame_of_quarter(const SectionStart& section, std::uint32_t quarter) noexcept {
    // Four quarters are the same number as one beat: the factor is a power of 2.
    return section_frames(seconds_of_bars(1, quarter, section.bpm * quarters_per_beat),
                          section.sample_rate);
}

std::uint32_t line_before(const SectionStart& section, std::uint32_t quarters,
                          std::uint64_t frame) noexcept {
    std::uint32_t first = 0;
    std::uint32_t last = section.bars * section.beats_per_bar * quarters_per_beat / quarters;
    while (last - first > 1) {
        const std::uint32_t middle = first + ((last - first) / 2);
        (frame_of_quarter(section, middle * quarters) <= frame ? first : last) = middle;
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

std::uint32_t MusicTimeline::quarters_between_lines(ChangeAt change_at) const noexcept {
    switch (change_at) {
    case ChangeAt::beat:
        return quarters_per_beat;
    case ChangeAt::bar:
        return playing_.beats_per_bar * quarters_per_beat;
    case ChangeAt::end:
    case ChangeAt::now:
        break;
    }
    return playing_.bars * playing_.beats_per_bar * quarters_per_beat;
}

std::uint64_t MusicTimeline::position_after_line(std::uint32_t quarters) const noexcept {
    const std::uint64_t frame =
        frame_of_quarter(playing_, line_before(playing_, quarters, frame_) * quarters);
    // A place far after the line would not fit.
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
    const std::uint32_t quarters = quarters_between_lines(change_at);
    if (change_at != ChangeAt::end && is_on_line(quarters)) {
        return {.frames = 0, .at_end = false};
    }
    const std::uint64_t target = frame_of_next_line(quarters);
    return {.frames = frames_up_to(target), .at_end = target == pass_frames_};
}

std::uint64_t MusicTimeline::frames_to_line(StartAt start_at) const noexcept {
    std::uint32_t quarters = 1;
    switch (start_at) {
    case StartAt::now:
        return 0;
    case StartAt::bar:
        quarters = playing_.beats_per_bar * quarters_per_beat;
        break;
    case StartAt::beat:
        quarters = quarters_per_beat;
        break;
    case StartAt::half_beat:
        quarters = quarters_per_beat / 2;
        break;
    case StartAt::quarter_beat:
        break;
    }
    if (playing_.group == 0 || is_on_line(quarters)) {
        return 0;
    }
    return frames_up_to(frame_of_next_line(quarters));
}

std::uint64_t MusicTimeline::frame_of_next_line(std::uint32_t quarters) const noexcept {
    return frame_of_quarter(playing_, (line_before(playing_, quarters, frame_) + 1) * quarters);
}

bool MusicTimeline::is_on_line(std::uint32_t quarters) const noexcept {
    return position_after_line(quarters) < playing_.step;
}

std::uint64_t MusicTimeline::frames_up_to(std::uint64_t target) const noexcept {
    // A longer time than this does not fit, and is much longer than a block.
    constexpr std::uint64_t most = 0x7FFFFFFFU;
    const std::uint64_t distance =
        (std::min(target - frame_, most) << position_fraction_bits) - fraction_;
    return (distance + playing_.step - 1) / playing_.step;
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
        const std::uint32_t quarters =
            quarters_between_lines(at_end ? ChangeAt::end : next.change_at);
        // The time since the line, which is less than an output frame when the
        // section waited for it.
        const std::uint64_t late = position_after_line(quarters);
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
