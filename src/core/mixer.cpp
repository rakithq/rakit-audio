#include "core/mixer.hpp"

#include "codec/wav.hpp"
#include "codec/wav_markers.hpp"
#include "core/bus_graph.hpp"
#include "core/bus_meter.hpp"
#include "core/command_queue.hpp"
#include "core/effects.hpp"
#include "core/markers.hpp"
#include "core/mix_loops.hpp"
#include "core/music_settings.hpp"
#include "core/music_timeline.hpp"
#include "core/panner.hpp"
#include "core/resampler.hpp"
#include "core/voice_source.hpp"
#include "rakit_audio_debug.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio {
namespace {

// The index of the first of `points` that a voice at `frame` still reaches. A
// region that ends at `frame` is over.
std::size_t first_marker_point(std::span<const MarkerPoint> points, std::uint64_t frame) noexcept {
    const auto found =
        std::ranges::partition_point(points, [frame](const MarkerPoint& point) noexcept {
            return point.frame < frame || (point.frame == frame && point.end);
        });
    return static_cast<std::size_t>(found - points.begin());
}

// How many of the next `most` frames of `voice` have all the frames that the
// resampler reads inside the pass (resample_inside()). A voice that stops goes
// only to the end of its fade.
std::uint32_t frames_inside(const Voice& voice, const SoundFrames& frames,
                            std::uint32_t most) noexcept {
    const std::uint64_t index = voice.position >> position_fraction_bits;
    if (index <= frames.pass_start || index + 2 >= frames.frame_count || voice.step == 0) {
        return 0;
    }
    const std::uint64_t end = std::uint64_t{frames.frame_count - 2} << position_fraction_bits;
    const std::uint64_t left = ((end - 1 - voice.position) / voice.step) + 1;
    const std::uint32_t count = voice.stopping ? std::min(most, voice.ramp_left) : most;
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(count, left));
}

bool is_mono(const Voice& voice) noexcept {
    return (voice.sound != nullptr ? voice.sound->channel_count() : voice.source.channel_count()) ==
           1;
}

} // namespace

void Mixer::render_block(float* block, std::uint32_t frame_count) noexcept {
    if (next_graph_ != nullptr && output_level_ == 0) {
        silent_frames_ = next_graph_->added_delay(*graph_);
        take_graph(*next_graph_);
        next_graph_ = nullptr;
    }
    Command command;
    while (next_graph_ == nullptr && commands_->pop(command)) {
        apply(command);
    }
    // A change of the music cuts the block, so that it is exact to the frame.
    for (std::uint32_t done = 0; done < frame_count;) {
        const MusicPart part = next_part(frame_count - done);
        render_part(block + (std::size_t{done} * channel_count_), part.frames);
        beat_clock_.play(music_, part.frames, part.music_frames);
        music_.advance(part.music_frames);
        if (part.changes) {
            change_music(part.at_end);
        }
        done += part.frames;
    }
    publish_music();
    if (next_graph_ != nullptr || output_level_ < ramp_frames_) {
        fade_output(block, frame_count);
    }
}

void Mixer::render_part(float* block, std::uint32_t frame_count) noexcept {
    graph_->begin_block(block, frame_count);
    for (VoiceSlot& slot : voices_) {
        if (slot.voice.active) {
            play(slot);
            // A voice that finished stored its last position (finish()).
            if (slot.voice.active) {
                slot.play_position.store(play_position(slot.voice), std::memory_order_relaxed);
            }
        }
    }
    graph_->end_block(block, frame_count, mono_, meter_);
    if (meter_ != nullptr) {
        meter_->end_block(frame_count, graph_->bus_count(),
                          graphs_taken_.load(std::memory_order_relaxed));
    }
}

void Mixer::publish_music() noexcept {
    const std::uint64_t state = (std::uint64_t{started_group_} << music_state_shift) |
                                (music_.playing() != 0 ? music_plays : 0) |
                                (followed_end_ ? music_followed_end : 0);
    music_state_.store(state, std::memory_order_release);
}

const Voice* Mixer::voice_of(std::uint32_t group) const noexcept {
    if (group == 0) {
        return nullptr;
    }
    const auto found = std::ranges::find_if(voices_, [group](const VoiceSlot& slot) noexcept {
        return slot.voice.active && slot.voice.group == group;
    });
    return found == voices_.end() ? nullptr : &found->voice;
}

Mixer::MusicPart Mixer::next_part(std::uint32_t frame_count) noexcept {
    MusicPart part{.frames = frame_count};
    const Voice* playing = voice_of(music_.playing());
    if (playing == nullptr) {
        // All its voices ended, or it has none.
        music_.stop();
    }
    const Voice* const waiting = voice_of(music_.waiting());
    // The beat of a section on a paused bus does not come. A section on another
    // bus, for example of a pause menu, starts at once.
    const bool no_beat = playing != nullptr && waiting != nullptr &&
                         graph_->is_paused(playing->bus) && !graph_->is_paused(waiting->bus);
    if (no_beat || music_.next_change().frames == 0) {
        change_music(false);
        playing = voice_of(music_.playing());
    }
    if (playing != nullptr && !(playing->waits && graph_->is_paused(playing->bus))) {
        part.music_frames = graph_->next_voice_frames(playing->bus, frame_count);
    }
    const std::uint32_t accent_frames = start_accents(part.music_frames);
    if (part.music_frames == 0) {
        return part;
    }
    const NextChange next = music_.next_change();
    if (accent_frames < std::min<std::uint64_t>(next.frames, part.music_frames)) {
        part.frames = accent_frames;
        part.music_frames = accent_frames;
        return part;
    }
    if (next.frames > part.music_frames) {
        return part;
    }
    part.frames = static_cast<std::uint32_t>(next.frames);
    part.music_frames = part.frames;
    part.changes = true;
    part.at_end = next.at_end;
    for (VoiceSlot& slot : voices_) {
        if (part.at_end && slot.voice.active && slot.voice.group == music_.playing()) {
            // An ending goes on under the next section.
            slot.voice.leaves_loop = slot.voice.has_ending && slot.voice.loop;
            slot.voice.holds_end = !slot.voice.has_ending;
        }
    }
    return part;
}

std::uint32_t Mixer::start_accents(std::uint32_t music_frames) noexcept {
    std::uint32_t next = music_frames;
    for (VoiceSlot& slot : voices_) {
        Voice& voice = slot.voice;
        // A voice in a pause waits for a line after it.
        if (!voice.active || !voice.held || voice.group != 0 || voice.paused ||
            graph_->is_paused(voice.bus)) {
            continue;
        }
        const std::uint64_t frames = music_frames > 0 ? music_.frames_to_line(voice.start_at) : 0;
        if (frames == 0) {
            voice.held = false;
            slot.released.store(voice.start_number, std::memory_order_release);
        } else {
            next = static_cast<std::uint32_t>(std::min<std::uint64_t>(next, frames));
        }
    }
    return next;
}

void Mixer::change_music(bool at_end) noexcept {
    const SectionChange change = music_.change(at_end);
    if (change.new_group != 0) {
        started_group_ = change.new_group;
        followed_end_ = change.at_end;
    }
    for (VoiceSlot& slot : voices_) {
        Voice& voice = slot.voice;
        if (!voice.active || voice.group == 0) {
            continue;
        }
        if (voice.group == change.new_group) {
            release(voice, change.position);
        } else if (voice.group == change.old_group && !change.at_end) {
            stop_voice(slot, change.fade_out_frames, true);
        } else if (voice.group == change.old_group && !voice.has_ending) {
            finish(slot);
        }
    }
}

void Mixer::release(Voice& voice, std::uint64_t position) noexcept {
    voice.held = false;
    if (voice.sound != nullptr) {
        voice.position = position;
        return;
    }
    const auto frames = static_cast<std::uint32_t>(position >> position_fraction_bits);
    voice.position = position & position_fraction_mask;
    voice.frame += frames;
    voice.behind += frames;
}

void Mixer::start_group(const SectionStart& section) noexcept {
    if (section.group == music_.playing()) {
        // It started right before its new start.
        return;
    }
    music_.wait_for(section);
}

void Mixer::cancel_music(std::uint32_t group) noexcept {
    if (!music_.cancel(group)) {
        return;
    }
    for (VoiceSlot& slot : voices_) {
        if (slot.voice.active && slot.voice.group == group) {
            finish(slot);
        }
    }
}

void Mixer::take_graph(BusGraph& graph) noexcept {
    if (graph_ == &default_graph_) {
        graph.take_master_state(*graph_);
    } else {
        graph.take_state(*graph_);
    }
    for (VoiceSlot& slot : voices_) {
        slot.voice.bus = graph.moved_bus(slot.voice.bus);
        slot.move.bus = graph.moved_bus(slot.move.bus);
    }
    graph_ = &graph;
    graphs_taken_.fetch_add(1, std::memory_order_release);
    if (meter_ != nullptr) {
        // The bus indexes of the levels change.
        meter_->reset();
    }
}

void Mixer::fade_output(float* block, std::uint32_t frame_count) noexcept {
    for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
        if (next_graph_ != nullptr) {
            output_level_ -= std::min(output_level_, 1U);
        } else if (silent_frames_ > 0) {
            --silent_frames_;
        } else if (output_level_ < ramp_frames_) {
            ++output_level_;
        }
        const float gain = static_cast<float>(output_level_) / static_cast<float>(ramp_frames_);
        float* samples = block + (std::size_t{frame} * channel_count_);
        for (std::uint32_t channel = 0; channel < channel_count_; ++channel) {
            samples[channel] *= gain;
        }
    }
}

void Mixer::play(VoiceSlot& slot) noexcept {
    Voice& voice = slot.voice;
    const bool paused = voice.paused || graph_->is_paused(voice.bus);
    if (voice.waits && !paused && !voice.held) {
        voice.waits = false;
    }
    // A voice that waits plays no frame.
    VoiceTarget pause;
    if (!voice.waits) {
        step_pause(voice, pause);
    }
    if (voice.presence == Presence::is_virtual) {
        move_virtual(slot, pause.frames);
        return;
    }
    if (voice.presence == Presence::leaving && !paused) {
        voice.presence = Presence::fading;
    }
    // A paused voice, and one on a paused bus, keeps its position.
    if (pause.frames > 0) {
        if (voice.leaves_loop) {
            leave_loop(slot);
            if (!voice.active) {
                return;
            }
        }
        VoiceTarget target = graph_->target(voice.bus);
        target.frames = pause.frames;
        target.voice_pause_start = pause.voice_pause_start;
        target.voice_pause_step = pause.voice_pause_step;
        mix(slot, target);
    }
    if (!voice.active) {
        return;
    }
    const bool silent = is_stopped(voice);
    if (voice.stopping && silent) {
        // The rest of the fade out would only wait for the resume.
        finish(slot);
    } else if (voice.presence != Presence::real && (silent || voice.presence_level == 0)) {
        leave(slot);
    } else if (voice.moves && (silent || voice.presence_level == 0)) {
        finish_move(slot);
    }
}

void Mixer::leave_loop(VoiceSlot& slot) noexcept {
    Voice& voice = slot.voice;
    voice.leaves_loop = false;
    // A virtual voice gets a new source when it is real again.
    const bool real = voice.presence != Presence::is_virtual;
    const std::uint64_t loop_end = voice.sound_frames;
    if (voice.exits_now && !voice.has_ending) {
        if (!real || voice.exit_fade_frames == 0) {
            finish(slot);
        } else if (!voice.stopping) {
            fade_out(voice, voice.exit_fade_frames);
        }
        return;
    }
    if (voice.sound != nullptr) {
        // The source can go from the loop to the ending, and the loop of the
        // mix over decoded samples stays short.
        voice.frame = voice.position >> position_fraction_bits;
        voice.position &= position_fraction_mask;
        SourceStart source;
        source.decoded = voice.sound;
        source.loop_start = voice.loop_start;
        source.loop_end = loop_end;
        source.pass_end = loop_end;
        voice.source.start(source, true, voice.frame, voice.later_pass);
        voice.sound = nullptr;
    }
    // The points up to the loop end are the same, so the next one stays.
    voice.markers = voice.all_markers;
    voice.marker_passes = 0;
    set_next_marker(voice, voice.next_marker);
    if (voice.exits_now) {
        if (real) {
            voice.source.cross_to_ending(loop_end,
                                         static_cast<std::uint32_t>(std::min<std::uint64_t>(
                                             voice.cross_frames, voice.frame_count - loop_end)));
        }
        skip_markers(voice, loop_end);
        voice.frame = loop_end + voice.behind;
    } else if (real) {
        // The frame of a stream of an unknown length went on over the loops.
        voice.frame = play_position(voice) >> position_fraction_bits;
        const std::uint64_t length = voice.source.sound_length();
        voice.source.leave_loop(voice.frame,
                                loop_end == Voice::unknown_length && length > 0 ? length : loop_end,
                                voice.behind);
    }
    voice.loop = false;
    voice.sound_frames = voice.frame_count;
}

void Mixer::fade_out(Voice& voice, std::uint32_t frames) noexcept {
    voice.ramp_start = voice.fade;
    voice.ramp_end = 0.0F;
    voice.ramp_frames = frames;
    voice.ramp_left = frames;
    voice.stopping = true;
}

void Mixer::step_pause(Voice& voice, VoiceTarget& target) const noexcept {
    const std::uint32_t frames = graph_->voice_frames(voice.bus);
    if (frames == 0) {
        // The bus makes no sound, so the pause of the voice needs no ramp.
        voice.pause_level = voice.paused ? 0 : ramp_frames_;
        return;
    }
    const auto ramp = static_cast<float>(ramp_frames_);
    // As for the pause of a bus (BusGraph::begin_block()), each frame that
    // the voice plays has a volume above 0.
    if (voice.paused) {
        target.frames = std::min(frames, voice.pause_level);
        target.voice_pause_start = static_cast<float>(voice.pause_level) / ramp;
        target.voice_pause_step = -1.0F / ramp;
        voice.pause_level -= target.frames;
        if (graph_->is_stopped(voice.bus)) {
            // The bus ended its ramp out first. The rest of this ramp would
            // move the voice on when the bus resumes.
            voice.pause_level = 0;
        }
        return;
    }
    if (voice.pause_level == 0 && graph_->is_paused(voice.bus)) {
        // The bus ramps out now: the voice waits for its resume.
        return;
    }
    target.frames = frames;
    if (voice.pause_level < ramp_frames_) {
        target.voice_pause_start = static_cast<float>(voice.pause_level + 1) / ramp;
        target.voice_pause_step = 1.0F / ramp;
        voice.pause_level = std::min(ramp_frames_, voice.pause_level + frames);
    }
}

void Mixer::set_paused(Voice& voice, bool paused) const noexcept {
    voice.paused = paused;
    if (paused && !voice.played) {
        voice.waits = true;
    } else if (paused && graph_->is_stopped(voice.bus)) {
        // It makes no sound now, so it needs no ramp out, also when its bus
        // resumes in this block.
        voice.pause_level = 0;
    }
}

void Mixer::leave(VoiceSlot& slot) noexcept {
    if (slot.voice.stopping) {
        finish(slot);
        return;
    }
    if (slot.voice.moves) {
        finish_move(slot);
    }
    slot.voice.presence = Presence::is_virtual;
    slot.voice.presence_level = 0;
    slot.voice.in_place = true;
    slot.left.store(slot.voice.leave_number, std::memory_order_release);
}

void Mixer::move_virtual(VoiceSlot& slot, std::uint32_t frames) noexcept {
    if (frames == 0) {
        return;
    }
    Voice& voice = slot.voice;
    if (voice.leaves_loop) {
        leave_loop(slot);
        if (!voice.active) {
            return;
        }
    }
    voice.played = true;
    voice.in_place = false;
    if (voice.ramp_left > 0) {
        voice.ramp_left -= std::min(voice.ramp_left, frames);
        voice.fade =
            ramp_value(voice.ramp_start, voice.ramp_end, voice.ramp_left, voice.ramp_frames);
    }
    if (voice.sound_frames == 0) {
        finish(slot);
        return;
    }
    voice.position += slot.virtual_step.load(std::memory_order_relaxed) * frames;
    bool ended = false;
    if (voice.sound != nullptr) {
        wrap_position(voice);
        ended = (voice.position >> position_fraction_bits) >= voice.sound_frames;
    } else {
        move_frame(voice, voice.position >> position_fraction_bits);
        voice.position &= position_fraction_mask;
        ended = voice.frame >= voice.sound_frames;
    }
    if (ended) {
        finish(slot);
    } else if (!voice.markers.empty()) {
        send_markers(voice);
    }
}

void Mixer::apply(const Command& command) noexcept {
    if (command.type == CommandType::set_debug) {
        timer_.set(command.debug);
        BusMeter* const meter =
            (command.debug.flags & RKAU_DEBUG_BUS_LEVELS) != 0 ? command.debug.meter : nullptr;
        if (meter != nullptr && meter_ == nullptr) {
            meter->reset();
        }
        meter_ = meter;
        return;
    }
    if (command.type == CommandType::set_mono) {
        mono_.set(command.mono);
        return;
    }
    if (command.type == CommandType::set_bus_graph) {
        if (command.graph->fades()) {
            next_graph_ = command.graph;
        } else {
            take_graph(*command.graph);
        }
        return;
    }
    if (command.type == CommandType::set_bus_paused) {
        graph_->set_paused(command.bus, command.paused);
        return;
    }
    if (command.type == CommandType::set_bus_ducking) {
        graph_->set_ducking(command.bus, command.ducking_gain, command.fade_frames);
        return;
    }
    if (command.type == CommandType::set_bus_value) {
        graph_->set_value(command.bus, command.value_kind, command.value, command.fade_frames);
        return;
    }
    if (command.type == CommandType::start_group) {
        start_group(command.section);
        return;
    }
    if (command.type == CommandType::change_group) {
        music_.set_leave(command.section.group, command.section.fade_out_frames,
                         command.section.plays_once);
        return;
    }
    if (command.type == CommandType::cancel_group) {
        cancel_music(command.group);
        return;
    }
    VoiceSlot& slot = voices_[command.voice];
    if (command.type == CommandType::start) {
        start(slot, command);
        return;
    }
    Voice& voice = slot.voice;
    if (!voice.active) {
        // It ended before the command came.
        return;
    }
    if (command.type == CommandType::stop) {
        stop(slot, command);
    } else if (command.type == CommandType::end_loop) {
        voice.leaves_loop = voice.loop;
        voice.exits_now = command.exits_now;
        voice.cross_frames = command.cross_frames;
        voice.exit_fade_frames = command.fade_frames;
    } else if (command.type == CommandType::set_values) {
        set_values(slot, command.start);
    } else if (command.type == CommandType::set_voice_paused) {
        set_paused(voice, command.paused);
    } else if (command.type == CommandType::make_virtual) {
        voice.presence = Presence::leaving;
        voice.leave_number = command.leave_number;
    } else {
        make_real(slot, command.start);
    }
}

void Mixer::start(VoiceSlot& slot, const Command& command) noexcept {
    const VoiceStart& start = command.start;
    const SourceStart& source = start.source;
    // A sound that starts in the middle would click with no fade.
    const std::uint32_t fade_in_frames = source.first_frame > 0
                                             ? std::max(start.fade_in_frames, ramp_frames_)
                                             : start.fade_in_frames;
    // Only the source knows the silence after the end of a short sound.
    const bool decoded = source.kind == SourceKind::decoded && !source.pads;
    const bool is_held = command.group != 0 || start.start_at != StartAt::now;
    Voice& voice = slot.voice;
    voice = Voice{
        .sound = decoded ? source.decoded : nullptr,
        .position = decoded ? source.first_frame << position_fraction_bits : 0,
        .step = start.step,
        .gain = start.gain,
        .gain_start = start.gain,
        .gain_end = start.gain,
        .gain_left = 0,
        .presence_level = start.real ? ramp_frames_ : 0,
        .pause_level = ramp_frames_,
        .leave_number = 0,
        .fade = fade_in_frames > 0 ? 0.0F : 1.0F,
        .ramp_start = 0.0F,
        .ramp_end = 1.0F,
        .ramp_frames = fade_in_frames,
        .ramp_left = fade_in_frames,
        .stopping = false,
        .waits = start.paused || is_held || graph_->is_paused(start.bus),
        .held = is_held,
        .start_at = start.start_at,
        .group = command.group,
        .paused = start.paused,
        .loop = source.loop,
        .leaves_loop = false,
        .exits_now = false,
        .active = true,
        .presence = start.real ? Presence::real : Presence::is_virtual,
        .late = false,
        .moves = false,
        .start_number = command.start_number,
        .bus = start.bus,
        .source = VoiceSource(),
        .markers = start.markers,
        .all_markers = start.markers,
        .next_marker = 0,
        .next_marker_frame = Voice::no_marker,
        .loop_marker = 0,
        .enters_regions = false,
        .jumps_regions = false,
        .sound_frames = source.pass_end == 0 && source.kind == SourceKind::stream
                            ? Voice::unknown_length
                            : source.pass_end,
        .loop_start = source.loop_start,
        .frame_count = source.frame_count == 0 && source.kind == SourceKind::stream
                           ? Voice::unknown_length
                           : source.frame_count,
        .has_ending = has_ending(source),
        .cross_frames = 0,
        .exit_fade_frames = 0,
        .first_frame = source.first_frame,
        .marker_passes = 0,
        .later_pass = false,
        .in_place = false,
        .played = false,
        .frame = decoded ? 0 : source.first_frame,
        .instance = start.instance,
        .event = start.event,
        .filter = VoiceFilter(),
        .spatial = start.spatial,
        .pans = start.pans,
        .pans_start = start.pans,
        .pans_end = start.pans,
        .pans_left = 0,
        .behind = 0,
    };
    if (start.real) {
        voice.filter.start(static_cast<double>(start.low_pass_hz),
                           static_cast<double>(start.high_pass_hz), sample_rate_, ramp_frames_);
        voice.source.start(source, source.loop, source.first_frame, false);
    }
    if (!voice.markers.empty()) {
        start_markers(voice, source.loop_end > 0);
    }
}

void Mixer::stop(VoiceSlot& slot, const Command& command) noexcept {
    if (slot.voice.group != 0 && slot.voice.group == music_.playing()) {
        // The music stops: it has no beat any more.
        music_.stop();
    }
    stop_voice(slot, command.fade_frames, command.keeps_shorter_fade);
}

void Mixer::stop_voice(VoiceSlot& slot, std::uint32_t fade_frames, bool keeps_shorter) noexcept {
    Voice& voice = slot.voice;
    // A voice that makes no sound needs no fade out: it would only keep the
    // voice, in a pause until the resume.
    if (fade_frames == 0 || voice.presence == Presence::is_virtual || is_stopped(voice)) {
        finish(slot);
        return;
    }
    if (keeps_shorter && voice.stopping && voice.ramp_left <= fade_frames) {
        return;
    }
    fade_out(voice, fade_frames);
}

void Mixer::set_values(VoiceSlot& slot, const VoiceStart& values) const noexcept {
    Voice& voice = slot.voice;
    if (voice.presence == Presence::is_virtual) {
        // It gets its other values when it is real.
        voice.bus = values.bus;
        return;
    }
    // A voice that did not play yet starts with the values, with no ramp.
    if (!voice.played || voice.moves || voice.bus != values.bus ||
        !voice.filter.has_filters(static_cast<double>(values.low_pass_hz),
                                  static_cast<double>(values.high_pass_hz))) {
        voice.step = values.step;
        voice.moves = true;
        slot.move = VoiceMove{
            .gain = values.gain,
            .pans = values.pans,
            .low_pass_hz = values.low_pass_hz,
            .high_pass_hz = values.high_pass_hz,
            .bus = values.bus,
        };
        if (!voice.played) {
            // The start of a sound plays as it is.
            finish_move(slot);
            voice.presence_level = ramp_frames_;
        } else if (is_stopped(voice)) {
            finish_move(slot);
        }
        return;
    }
    voice.gain_start = voice.gain;
    voice.gain_end = values.gain;
    voice.gain_left = ramp_frames_;
    voice.step = values.step;
    if (voice.spatial) {
        voice.pans_start = voice.pans;
        voice.pans_end = values.pans;
        voice.pans_left = ramp_frames_;
    }
    voice.filter.set(static_cast<double>(values.low_pass_hz),
                     static_cast<double>(values.high_pass_hz));
}

void Mixer::finish_move(VoiceSlot& slot) const noexcept {
    Voice& voice = slot.voice;
    const VoiceMove& move = slot.move;
    voice.moves = false;
    voice.presence_level = 0;
    voice.bus = move.bus;
    voice.gain = move.gain;
    voice.gain_left = 0;
    voice.pans = move.pans;
    voice.pans_left = 0;
    voice.filter.start(static_cast<double>(move.low_pass_hz),
                       static_cast<double>(move.high_pass_hz), sample_rate_, ramp_frames_);
}

void Mixer::make_real(VoiceSlot& slot, const VoiceStart& values) noexcept {
    Voice& voice = slot.voice;
    if (voice.presence != Presence::is_virtual) {
        // It still plays: the volume goes up again from where it is.
        voice.presence = Presence::real;
        set_values(slot, values);
        return;
    }
    voice.presence = Presence::real;
    voice.bus = values.bus;
    voice.step = values.step;
    voice.gain = values.gain;
    voice.gain_left = 0;
    voice.pans = values.pans;
    voice.pans_left = 0;
    // A filter that did not change goes on after a pause. With another
    // cutoff it starts again: a move from the old cutoff would let the player
    // hear the sound as it was before the pause.
    const auto low_pass_hz = static_cast<double>(values.low_pass_hz);
    const auto high_pass_hz = static_cast<double>(values.high_pass_hz);
    if (!voice.in_place || !voice.filter.has_cutoffs(low_pass_hz, high_pass_hz)) {
        voice.filter.start(low_pass_hz, high_pass_hz, sample_rate_, ramp_frames_);
    }
    // After a pause, the sound plays on with no new start: a resume can
    // bring back all voices in one block.
    if (voice.sound == nullptr && !(voice.in_place && values.keeps_reader)) {
        voice.source.start(values.source, voice.loop, voice.frame, voice.later_pass);
    }
    // The start of a sound plays as it is, and after a pause the bus or the
    // pause of the voice fades in.
    voice.presence_level = !voice.played || is_stopped(voice) ? ramp_frames_ : 0;
}

void Mixer::mix(VoiceSlot& slot, const VoiceTarget& target) noexcept {
    slot.voice.played = true;
    if (slot.voice.spatial) {
        mix_spatial(slot, target);
    } else if (is_mono(slot.voice)) {
        mix_mono(slot, target);
    } else if (slot.voice.filter.active()) {
        mix_filtered(slot, target);
    } else {
        mix_unfiltered(slot, target, channel_count_);
    }
    // The markers that the block reached, once for each block, so that the
    // loops of the mix keep only counts. A voice that finished sent them.
    if (slot.voice.active && !slot.voice.markers.empty()) {
        send_markers(slot.voice);
    }
}

VoiceTarget Mixer::work_target(const VoiceTarget& target, std::size_t stride) noexcept {
    std::ranges::fill(std::span(work_buffer_).first(target.frames * stride), 0.0F);
    VoiceTarget work = target;
    work.buffer = work_buffer_.data();
    return work;
}

void Mixer::mix_mono(VoiceSlot& slot, const VoiceTarget& target) noexcept {
    mix_unfiltered(slot, work_target(target, 1), 1);
    filter_work(slot.voice, target, 1);
    // A mono sound goes to front left and front right.
    if (channel_count_ == 2) {
        constexpr std::array<float, 2> both = {1.0F, 1.0F};
        loops_->pan_stereo(work_buffer_.data(), both.data(), target.buffer, target.frames);
        return;
    }
    float* out = target.buffer;
    for (const float sample : std::span(work_buffer_).first(target.frames)) {
        out[0] += sample;
        out[1] += sample;
        out += channel_count_;
    }
}

void Mixer::mix_filtered(VoiceSlot& slot, const VoiceTarget& target) noexcept {
    constexpr std::size_t channels = 2;
    mix_unfiltered(slot, work_target(target, channels), channels);
    filter_work(slot.voice, target, channels);
    const std::span<const float> work(work_buffer_);
    for (std::size_t frame = 0; frame < target.frames; ++frame) {
        float* out = target.buffer + (frame * channel_count_);
        out[0] += work[frame * channels];
        out[1] += work[(frame * channels) + 1];
    }
}

void Mixer::filter_work(Voice& voice, const VoiceTarget& target, std::size_t stride) noexcept {
    if (!voice.filter.active()) {
        return;
    }
    if (stride == 1) {
        voice.filter.process_mono(*loops_, work_buffer_.data(), target.frames);
    } else {
        voice.filter.process(work_buffer_.data(), target.frames);
    }
    if (!fades(voice, target)) {
        return;
    }
    float* samples = work_buffer_.data();
    for (std::uint32_t frame = 0; frame < target.frames; ++frame) {
        const float gain = ramp_fades(voice, target, frame);
        for (float& sample : std::span(samples, stride)) {
            sample *= gain;
        }
        samples += stride;
    }
}

void Mixer::ramp_pans(Voice& voice) const noexcept {
    const std::span<float> pans(voice.pans);
    const std::span<const float> starts(voice.pans_start);
    const std::span<const float> ends(voice.pans_end);
    for (std::size_t channel = 0; channel < channel_count_; ++channel) {
        pans[channel] = ramp_value(starts[channel], ends[channel], voice.pans_left, ramp_frames_);
    }
}

void Mixer::mix_spatial(VoiceSlot& slot, const VoiceTarget& target) noexcept {
    Voice& voice = slot.voice;
    const std::size_t channels = is_mono(voice) ? 1 : 2;
    mix_unfiltered(slot, work_target(target, channels), channels);
    filter_work(voice, target, channels);
    if (channels == 2) {
        constexpr float half = 0.5F;
        const std::span<float> work(work_buffer_);
        for (std::size_t frame = 0; frame < target.frames; ++frame) {
            work[frame] = half * (work[2 * frame] + work[(2 * frame) + 1]);
        }
    }
    // A loop for each channel count, so that the compiler knows the layout
    // of the frames.
    constexpr std::uint32_t stereo = 2;
    constexpr std::uint32_t surround_5_1 = 6;
    constexpr std::uint32_t surround_7_1 = 8;
    if (channel_count_ == stereo) {
        pan_frames<stereo>(voice, target);
    } else if (channel_count_ == surround_5_1) {
        pan_frames<surround_5_1>(voice, target);
    } else {
        pan_frames<surround_7_1>(voice, target);
    }
}

template <std::uint32_t Channels>
void Mixer::pan_frames(Voice& voice, const VoiceTarget& target) noexcept {
    const float* samples = work_buffer_.data();
    float* out = target.buffer;
    const auto add_frame = [&](std::span<const float, Channels> shares) noexcept {
        for (std::size_t channel = 0; channel < Channels; ++channel) {
            out[channel] += *samples * shares[channel];
        }
        ++samples;
        out += Channels;
    };
    // The frames of the ramp of the shares, then the frames with fixed
    // shares.
    std::uint32_t left = target.frames;
    if constexpr (Channels == 2) {
        if (const std::uint32_t ramped = std::min(left, voice.pans_left); ramped > 0) {
            const auto ramp_of = [&](std::size_t channel) noexcept {
                return Ramp{
                    .start = std::span(voice.pans_start)[channel],
                    .end = std::span(voice.pans_end)[channel],
                    .left = voice.pans_left,
                    .length = ramp_frames_,
                };
            };
            const std::array<Ramp, Channels> shares = {ramp_of(0), ramp_of(1)};
            loops_->pan_stereo_ramp(samples, shares.data(), out, ramped);
            voice.pans_left -= ramped;
            ramp_pans(voice);
            samples += ramped;
            out += std::size_t{ramped} * Channels;
            left -= ramped;
        }
    }
    for (; left > 0 && voice.pans_left > 0; --left) {
        // A straight ramp that reaches its end values at its last frame.
        --voice.pans_left;
        ramp_pans(voice);
        add_frame(std::span<const float>(voice.pans).first<Channels>());
    }
    if constexpr (Channels == 2) {
        loops_->pan_stereo(samples, voice.pans.data(), out, left);
    } else if constexpr (Channels == max_channels) {
        loops_->pan_7_1(samples, voice.pans.data(), out, left);
    } else {
        std::array<float, Channels> shares{};
        std::ranges::copy(std::span<const float>(voice.pans).first<Channels>(), shares.begin());
        for (; left > 0; --left) {
            add_frame(shares);
        }
    }
}

void Mixer::mix_unfiltered(VoiceSlot& slot, const VoiceTarget& target,
                           std::size_t stride) noexcept {
    // A loop for each channel count and for a ramp or none, so that the
    // compiler knows the layout of the frames, and the loop of a voice whose
    // values do not change does no ramp work.
    const Voice& voice = slot.voice;
    const bool ramp = voice.gain_left > 0 || (!voice.filter.active() && fades(voice, target));
    if (slot.voice.sound == nullptr && slot.voice.source.channel_count() == 2) {
        if (ramp) {
            mix_source<2, true>(slot, target, stride);
        } else {
            mix_source<2, false>(slot, target, stride);
        }
    } else if (slot.voice.sound == nullptr) {
        if (ramp) {
            mix_source<1, true>(slot, target, stride);
        } else {
            mix_source<1, false>(slot, target, stride);
        }
    } else if (slot.voice.sound->channel_count() == 2) {
        if (ramp) {
            mix_channels<2, true>(slot, target, stride);
        } else {
            mix_channels<2, false>(slot, target, stride);
        }
    } else if (ramp) {
        mix_channels<1, true>(slot, target, stride);
    } else {
        mix_channels<1, false>(slot, target, stride);
    }
}

float Mixer::ramp_fades(Voice& voice, const VoiceTarget& target,
                        std::uint32_t frame) const noexcept {
    float presence = 1.0F;
    if (voice.presence == Presence::fading || voice.moves) {
        voice.presence_level -= std::min(voice.presence_level, 1U);
    } else if (voice.presence == Presence::real && voice.presence_level < ramp_frames_) {
        ++voice.presence_level;
    }
    if (voice.presence_level < ramp_frames_) {
        presence = static_cast<float>(voice.presence_level) / static_cast<float>(ramp_frames_);
    }
    const auto position = static_cast<float>(frame);
    return presence * std::min(target.pause_start + (target.pause_step * position), 1.0F) *
           std::min(target.voice_pause_start + (target.voice_pause_step * position), 1.0F);
}

float Mixer::ramp_gain(Voice& voice, const VoiceTarget& target,
                       std::uint32_t frame) const noexcept {
    if (voice.gain_left > 0) {
        // A straight ramp that reaches its end value at its last frame.
        --voice.gain_left;
        voice.gain = ramp_value(voice.gain_start, voice.gain_end, voice.gain_left, ramp_frames_);
    }
    return voice.filter.active() ? voice.gain : voice.gain * ramp_fades(voice, target, frame);
}

template <bool Ramps>
float Mixer::next_gain(Voice& voice, const VoiceTarget& target,
                       std::uint32_t frame) const noexcept {
    if (voice.ramp_left > 0) {
        // A straight ramp that reaches its end value at its last frame.
        --voice.ramp_left;
        voice.fade =
            ramp_value(voice.ramp_start, voice.ramp_end, voice.ramp_left, voice.ramp_frames);
    }
    return (Ramps ? ramp_gain(voice, target, frame) : voice.gain) * voice.fade;
}

template <bool Ramps>
void Mixer::mix_mono_run(Voice& voice, const VoiceTarget& target, const float* samples,
                         std::uint64_t position, std::uint32_t first,
                         std::uint32_t count) noexcept {
    float* const out = target.buffer + first;
    if (!Ramps && voice.ramp_left == 0) {
        loops_->resample(samples, position, voice.step, voice.gain * voice.fade, out, count);
        return;
    }
    if (voice.ramp_left == 0 && (voice.filter.active() || !fades(voice, target))) {
        // Only the volume of the voice ramps, as for each 3D sound that moves.
        loops_->resample(samples, position, voice.step, voice.fade, out, count);
        const std::uint32_t ramped = std::min(count, voice.gain_left);
        if (ramped > 0) {
            loops_->ramp(
                Ramp{
                    .start = voice.gain_start,
                    .end = voice.gain_end,
                    .left = voice.gain_left,
                    .length = ramp_frames_,
                },
                out, ramped);
            voice.gain_left -= ramped;
            voice.gain =
                ramp_value(voice.gain_start, voice.gain_end, voice.gain_left, ramp_frames_);
        }
        for (std::uint32_t index = ramped; index < count; ++index) {
            out[index] *= voice.gain;
        }
        return;
    }
    loops_->resample(samples, position, voice.step, 1.0F, out, count);
    for (std::uint32_t index = 0; index < count; ++index) {
        out[index] *= next_gain<Ramps>(voice, target, first + index);
    }
}

template <std::uint32_t Channels, bool Ramps>
void Mixer::mix_channels(VoiceSlot& slot, VoiceTarget target, std::size_t stride) noexcept {
    Voice& voice = slot.voice;
    const codec::DecodedSound& sound = *voice.sound;
    SoundFrames frames{
        .samples = sound.samples(),
        .frame_count = static_cast<std::size_t>(voice.sound_frames),
        .channel_count = sound.channel_count(),
        .loop_start = static_cast<std::size_t>(voice.loop_start),
        .pass_start = voice.later_pass ? static_cast<std::size_t>(voice.loop_start) : 0,
        .holds_end = voice.holds_end,
    };
    if ((voice.position >> position_fraction_bits) >= frames.frame_count) {
        // A sound with no frames.
        finish(slot);
        return;
    }
    // Locals, so that the writes to the buffer cannot change them.
    float* const buffer = target.buffer;
    const std::uint32_t frame_count = target.frames;
    const std::size_t channel_count = stride;
    const auto mix_frame = [&](std::uint32_t frame, const StereoFrame& value) noexcept {
        const float gain = next_gain<Ramps>(voice, target, frame);
        // A stereo sound goes to front left and front right, the first two
        // channels of each output layout.
        float* out = buffer + (std::size_t{frame} * channel_count);
        out[0] += value.left * gain;
        if constexpr (Channels == 2) {
            out[1] += value.right * gain;
        }
        voice.position += voice.step;
    };
    for (std::uint32_t frame = 0; frame < frame_count;) {
        // Most frames are inside the pass. This loop over them has no check of
        // the position: a check for each frame takes much of the time of the mix.
        const std::uint32_t inside = frames_inside(voice, frames, frame_count - frame);
        if constexpr (Channels == 1) {
            if (inside > 0) {
                const std::uint64_t index = voice.position >> position_fraction_bits;
                mix_mono_run<Ramps>(voice, target, frames.samples + (index - 1),
                                    voice.position & position_fraction_mask, frame, inside);
                voice.position += voice.step * inside;
                frame += inside;
            }
        } else {
            for (const std::uint32_t end = frame + inside; frame < end; ++frame) {
                mix_frame(frame, resample_inside<Channels>(frames.samples, voice.position));
            }
        }
        if (inside == 0) {
            mix_frame(frame, resample_channels<Channels>(frames, voice.position, voice.loop));
            ++frame;
        }
        if (wrap_position(voice)) {
            frames.pass_start = frames.loop_start;
        }
        // The voice finishes right after its last frame, so that the next
        // update sees the end.
        if ((voice.stopping && voice.ramp_left == 0) ||
            (voice.position >> position_fraction_bits) >= frames.frame_count) {
            finish(slot);
            return;
        }
    }
}

std::uint64_t Mixer::play_position(const Voice& voice) noexcept {
    // A voice that decodes while it plays keeps only the fraction in its
    // position: the frame is apart.
    if (voice.sound != nullptr) {
        return voice.position;
    }
    std::uint64_t frame = voice.frame;
    // The mixer does not know the length of a Vorbis stream of a whole file or
    // of a decoder plug-in with no frame count, so its frame goes on over the
    // loops, or to the unknown length at the end.
    if (voice.sound_frames == Voice::unknown_length) {
        const std::uint64_t length = voice.source.sound_length();
        if (frame == Voice::unknown_length) {
            frame = voice.source.next_frame();
        } else if (voice.loop && length > voice.loop_start && frame >= length) {
            frame = voice.loop_start + ((frame - voice.loop_start) % (length - voice.loop_start));
        }
    }
    return (frame << position_fraction_bits) | voice.position;
}

bool Mixer::wrap_position(Voice& voice) noexcept {
    const std::uint64_t index = voice.position >> position_fraction_bits;
    if (!voice.loop || index < voice.sound_frames) {
        return false;
    }
    // Back by whole lengths of the loop, also when one step is longer than the
    // loop. Each one is a pass of the markers.
    const std::uint64_t over = index - voice.loop_start;
    const std::uint64_t length = voice.sound_frames - voice.loop_start;
    voice.later_pass = true;
    voice.marker_passes += static_cast<std::uint32_t>(over / length);
    voice.position = ((voice.loop_start + (over % length)) << position_fraction_bits) |
                     (voice.position & position_fraction_mask);
    return true;
}

void Mixer::move_frame(Voice& voice, std::uint64_t frames) noexcept {
    voice.frame += frames;
    if (voice.loop && voice.frame >= voice.sound_frames) {
        const std::uint64_t over = voice.frame - voice.loop_start;
        const std::uint64_t length = voice.sound_frames - voice.loop_start;
        voice.later_pass = true;
        voice.marker_passes += static_cast<std::uint32_t>(over / length);
        voice.frame = voice.loop_start + (over % length);
    }
}

template <std::uint32_t Channels, bool Ramps>
std::uint32_t Mixer::mix_source_part(Voice& voice, const VoiceTarget& target, std::size_t stride,
                                     const SourcePart& part) noexcept {
    // Locals, so that the writes to the buffer cannot change them.
    const float* const left = source_buffer_.left.data();
    const std::uint32_t frames = part.end - part.first;
    // A voice that stops goes only to the end of its fade.
    const std::uint32_t count = voice.stopping ? std::min(frames, voice.ramp_left) : frames;
    if constexpr (Channels == 1) {
        mix_mono_run<Ramps>(voice, target, left, part.position, part.first, count);
    } else {
        const float* const right = source_buffer_.right.data();
        const std::uint64_t step = voice.step;
        std::uint64_t position = part.position;
        float* out = target.buffer + (std::size_t{part.first} * stride);
        const bool ramps = Ramps || voice.ramp_left > 0;
        float gain = voice.gain * voice.fade;
        for (std::uint32_t index = 0; index < count; ++index) {
            if (ramps) {
                gain = next_gain<Ramps>(voice, target, part.first + index);
            }
            out[0] += resample_after_first(left, position) * gain;
            out[1] += resample_after_first(right, position) * gain;
            out += stride;
            position += step;
        }
    }
    return count;
}

template <std::uint32_t Channels, bool Ramps>
void Mixer::mix_source(VoiceSlot& slot, const VoiceTarget& target, std::size_t stride) noexcept {
    Voice& voice = slot.voice;
    VoiceSource& source = voice.source;
    constexpr std::uint64_t one_frame = std::uint64_t{1} << position_fraction_bits;
    constexpr std::uint64_t max_position =
        (std::uint64_t{SourceBuffer::max_advance} << position_fraction_bits) |
        position_fraction_mask;
    std::uint32_t done = 0;
    std::uint32_t moves = 0;
    // A part that moves the source on can have no frame of the block.
    while (done < target.frames || voice.behind > 0) {
        // The positions count from the frame that the source is at. A part
        // ends with the block, or where its next frame would play after the
        // frames that one read gives.
        const std::uint64_t start =
            (std::uint64_t{voice.behind} << position_fraction_bits) | voice.position;
        SourcePart part{.first = done, .end = target.frames, .position = start};
        if (start > max_position) {
            if (moved_enough(voice, moves++, target.frames)) {
                skip_frames(slot, target.frames - done);
                return;
            }
            part.end = done;
        } else if (voice.step > 0) {
            part.end = static_cast<std::uint32_t>(std::min<std::uint64_t>(
                target.frames, done + ((max_position - start) / voice.step) + 1));
        }
        const std::uint64_t whole =
            (start + (voice.step * (part.end - part.first))) >> position_fraction_bits;
        const auto wanted =
            static_cast<std::uint32_t>(std::min<std::uint64_t>(whole, SourceBuffer::max_advance));
        const SourceRead read = source.read(source_buffer_, wanted);
        hold_end(voice, wanted + SourceBuffer::frames_ahead);
        const bool late = !read.ended && read.frames < wanted + SourceBuffer::frames_ahead;
        // The frames where the voice can play. While more frames come, the
        // resampler needs the two frames after the play position.
        const std::uint32_t playable =
            late ? read.frames - std::min(read.frames, SourceBuffer::frames_ahead - 1)
                 : read.frames;
        if (start >= playable * one_frame) {
            part.end = part.first;
        } else if (voice.step > 0) {
            part.end = static_cast<std::uint32_t>(std::min<std::uint64_t>(
                part.end, part.first + (((playable * one_frame) - 1 - start) / voice.step) + 1));
        }
        voice.late = voice.late && part.end == part.first;
        const std::uint32_t mixed = mix_source_part<Channels, Ramps>(voice, target, stride, part);
        done += mixed;
        if (voice.stopping && voice.ramp_left == 0) {
            // The markers up to the last frame that played.
            move_frame(voice, ((start + (voice.step * (mixed - 1))) >> position_fraction_bits) -
                                  voice.behind);
            finish(slot);
            return;
        }
        const std::uint64_t end = start + (voice.step * mixed);
        const auto end_frame = static_cast<std::uint32_t>(end >> position_fraction_bits);
        // The voice finishes right after its last frame, so that the next
        // update sees the end.
        if (read.ended && end_frame >= read.frames) {
            end_source(slot);
            return;
        }
        move_frame(voice, end_frame - voice.behind);
        const std::uint32_t advance = std::min(late ? playable : wanted, end_frame);
        source.advance(source_buffer_, advance);
        voice.behind = end_frame - advance;
        voice.position = end & position_fraction_mask;
        if (late) {
            underrun(voice, read);
            skip_frames(slot, target.frames - done);
            return;
        }
    }
}

void Mixer::hold_end(const Voice& voice, std::uint32_t frames) noexcept {
    if (!voice.holds_end) {
        return;
    }
    // The frame before the first one is at 0.
    const std::uint64_t pass = voice.sound_frames + voice.behind - voice.frame;
    if (pass < frames) {
        const auto last = static_cast<std::size_t>(pass);
        const std::size_t held = frames - last;
        for (const std::span<float> samples :
             {std::span(source_buffer_.left), std::span(source_buffer_.right)}) {
            std::ranges::fill(samples.subspan(last + 1, held), samples[last]);
        }
    }
}

bool Mixer::moved_enough(const Voice& voice, std::uint32_t reads, std::uint32_t frames) noexcept {
    // The place of the layer moves on in each block too: these reads only
    // hold it, and two more reads bring the layer nearer.
    const std::uint64_t moved = (voice.step * frames) >> position_fraction_bits;
    return voice.group != 0 && reads >= 2 + (moved / SourceBuffer::max_advance);
}

void Mixer::underrun(Voice& voice, const SourceRead& read) noexcept {
    if (!voice.late && !read.damaged) {
        voice.late = true;
        underruns_.fetch_add(1, std::memory_order_relaxed);
    }
}

void Mixer::skip_frames(VoiceSlot& slot, std::uint32_t silent_frames) noexcept {
    Voice& voice = slot.voice;
    if (voice.group != 0) {
        const std::uint64_t position = voice.position + (voice.step * silent_frames);
        const auto frames = static_cast<std::uint32_t>(position >> position_fraction_bits);
        move_frame(voice, frames);
        voice.position = position & position_fraction_mask;
        voice.behind += frames;
        if (voice.loop) {
            // All passes have the same frames.
            voice.behind = static_cast<std::uint32_t>(voice.behind % voice.sound_frames);
        }
    }
    // The fades and the gain ramp go on in the silence, so that a stop ends
    // the voice in its time also while the stream waits.
    if (voice.gain_left > 0) {
        voice.gain_left -= std::min(voice.gain_left, silent_frames);
        voice.gain = ramp_value(voice.gain_start, voice.gain_end, voice.gain_left, ramp_frames_);
    }
    if (voice.ramp_left > 0) {
        voice.ramp_left -= std::min(voice.ramp_left, silent_frames);
        voice.fade =
            ramp_value(voice.ramp_start, voice.ramp_end, voice.ramp_left, voice.ramp_frames);
    }
    if (voice.stopping && voice.ramp_left == 0) {
        finish(slot);
    }
}

void Mixer::start_markers(Voice& voice, bool loop_is_cut) noexcept {
    const auto first_point = [&voice](std::uint64_t frame) noexcept {
        return first_marker_point(voice.markers, frame);
    };
    if (loop_is_cut) {
        // The loop goes back at its end, so it reaches no marker there. A
        // region that ends there is over.
        voice.markers = voice.markers.first(first_point(voice.sound_frames));
    }
    const auto has_region = [&voice](const auto& reached) noexcept {
        return std::ranges::any_of(voice.markers, [&reached](const MarkerPoint& point) noexcept {
            return !point.end && reached(point.frame, point.frame + point.marker->length);
        });
    };
    if (voice.first_frame > 0) {
        voice.enters_regions =
            has_region([&voice](std::uint64_t start, std::uint64_t end) noexcept {
                return start < voice.first_frame && end > voice.first_frame;
            });
    }
    if (voice.loop && (loop_is_cut || voice.loop_start > 0)) {
        voice.loop_marker = static_cast<std::uint32_t>(first_point(voice.loop_start));
        voice.jumps_regions = has_region([&voice](std::uint64_t start, std::uint64_t end) noexcept {
            return end > voice.sound_frames || (start < voice.loop_start && end > voice.loop_start);
        });
    }
    set_next_marker(voice, first_point(voice.first_frame));
}

void Mixer::send_marker(const Voice& voice, const codec::WavMarker* marker, bool end) noexcept {
    if (!markers_->push(MarkerReached{
            .instance = voice.instance,
            .marker = marker,
            .event = voice.event,
            .end = end,
        })) {
        dropped_markers_.fetch_add(1, std::memory_order_relaxed);
    }
}

template <class Reached>
void Mixer::send_regions(const Voice& voice, bool end, const Reached& reached) noexcept {
    for (const MarkerPoint& point : voice.markers) {
        if (!point.end && reached(point.frame, point.frame + point.marker->length)) {
            send_marker(voice, point.marker, end);
        }
    }
}

void Mixer::send_jump(const Voice& voice) noexcept {
    const std::uint64_t from = voice.sound_frames;
    const std::uint64_t target = voice.loop_start;
    send_regions(voice, true, [&](std::uint64_t start, std::uint64_t end) noexcept {
        return start >= target && end > from;
    });
    send_regions(voice, false, [&](std::uint64_t start, std::uint64_t end) noexcept {
        return start < target && end > target && end <= from;
    });
}

void Mixer::skip_markers(Voice& voice, std::uint64_t ending) noexcept {
    set_next_marker(voice, first_marker_point(voice.markers, ending));
    if (!voice.played) {
        // It starts in its ending.
        voice.enters_regions = true;
        voice.first_frame = ending;
        return;
    }
    const std::uint64_t from = voice.frame;
    send_regions(voice, true, [&](std::uint64_t start, std::uint64_t end) noexcept {
        return start <= from && end > from && end <= ending;
    });
    send_regions(voice, false, [&](std::uint64_t start, std::uint64_t end) noexcept {
        return start > from && start < ending && end > ending;
    });
}

void Mixer::set_next_marker(Voice& voice, std::size_t index) noexcept {
    voice.next_marker = static_cast<std::uint32_t>(index);
    voice.next_marker_frame =
        index < voice.markers.size() ? voice.markers[index].frame : Voice::no_marker;
}

void Mixer::reach_markers(Voice& voice, std::uint64_t frame) noexcept {
    const std::span<const MarkerPoint> points = voice.markers;
    std::size_t next = voice.next_marker;
    for (; next < points.size() && points[next].frame <= frame; ++next) {
        send_marker(voice, points[next].marker, points[next].end);
    }
    set_next_marker(voice, next);
}

void Mixer::end_source(VoiceSlot& slot) noexcept {
    // At the end of the sound, the markers up to the end fire; after a
    // failed read, only the ones that played.
    if (!slot.voice.source.failed()) {
        slot.voice.frame = slot.voice.sound_frames;
    }
    finish(slot);
}

void Mixer::send_markers(Voice& voice) noexcept {
    if (voice.enters_regions) {
        voice.enters_regions = false;
        send_regions(voice, false, [&voice](std::uint64_t start, std::uint64_t end) noexcept {
            return start < voice.first_frame && end > voice.first_frame;
        });
    }
    for (; voice.marker_passes > 0; --voice.marker_passes) {
        // The rest of a pass, then the next pass from its first point.
        reach_markers(voice, voice.sound_frames);
        if (voice.jumps_regions) {
            send_jump(voice);
        }
        set_next_marker(voice, voice.loop_marker);
    }
    const std::uint64_t frame =
        voice.sound != nullptr ? voice.position >> position_fraction_bits : voice.frame;
    if (frame >= voice.next_marker_frame) {
        reach_markers(voice, frame);
    }
}

void Mixer::finish(VoiceSlot& slot) noexcept {
    // The markers come before the "finished" value, so that the game thread
    // gives them before the "ended" notification.
    if (slot.voice.played && !slot.voice.markers.empty()) {
        send_markers(slot.voice);
    }
    slot.voice.active = false;
    // The next instance on the voice sets its position after it reads the
    // "finished" value, so this store comes before it.
    slot.play_position.store(play_position(slot.voice), std::memory_order_relaxed);
    slot.finished.store(slot.voice.start_number, std::memory_order_release);
}

} // namespace rakit::audio
