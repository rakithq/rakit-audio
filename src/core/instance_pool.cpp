#include "core/instance_pool.hpp"

#include "core/command_queue.hpp"
#include "core/decibels.hpp"
#include "core/error.hpp"
#include "core/event_settings.hpp"
#include "core/mixer.hpp"
#include "core/music_settings.hpp"
#include "core/music_timeline.hpp"
#include "core/panner.hpp"
#include "core/param_values.hpp"
#include "core/parameters.hpp"
#include "core/play_values.hpp"
#include "core/prepare.hpp"
#include "core/resampler.hpp"
#include "core/source_pool.hpp"
#include "core/voice_source.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <span>

namespace rakit::audio {
namespace {

constexpr unsigned generation_shift = 32;
constexpr std::uint64_t index_mask = 0xFFFFFFFFU;

// The command that fades `voice` out over `fade_frames` frames, then stops
// it.
Command stop_command(std::uint32_t voice, std::uint32_t fade_frames,
                     bool keeps_shorter_fade) noexcept {
    return Command{
        .type = CommandType::stop,
        .voice = voice,
        .start_number = 0,
        .start = VoiceStart(),
        .fade_frames = fade_frames,
        .keeps_shorter_fade = keeps_shorter_fade,
    };
}

// The volume of the voice of `plan`: its own gain, and the distance and the
// cone of a 3D voice.
float voice_gain(const VoicePlan& plan) noexcept {
    return plan.gain * static_cast<float>(plan.place.gain);
}

// An instance whose voice is quieter than -80 dB makes no sound that a
// player can hear.
constexpr float quietest_gain = 1e-4F;

// A voice keeps its instance until another one is 3 dB louder, so that two
// sounds of about the same volume do not take turns.
constexpr double keep_voice_db = 3.0;

// The number after `count`, which is never 0.
std::uint32_t next_number(std::uint32_t count) noexcept {
    return count == std::numeric_limits<std::uint32_t>::max() ? 1 : count + 1;
}

bool is_stream(const Instance& instance) noexcept {
    return instance.source.stream != SourceTicket::none;
}

// True for an instance that has a real voice for its whole life. A stream
// would have to read its file again after a time with no voice, and the
// layers of the music must stay together.
bool has_fixed_voice(const Instance& instance) noexcept {
    return is_stream(instance) || is_music(instance);
}

// True for an instance with a fixed voice that needs reader memory.
bool has_fixed_decoder(const Instance& instance) noexcept {
    return is_music(instance) && instance.start.voice.sound != nullptr &&
           needs_decoder(instance.start.voice.sound->kind);
}

// True for an instance that can become virtual, and real again. An instance
// that fades out for a stop can only lose its voice.
bool can_lose_voice(const Instance& instance) noexcept {
    if (instance.start.voice.sound == nullptr || has_fixed_voice(instance)) {
        return false;
    }
    if (instance.phase == InstancePhase::stopping) {
        // With no fade, the voice ends with the commands of this update.
        return instance.voice == VoiceState::real &&
               (!instance.stop_requested || instance.fade_frames > 0);
    }
    return instance.phase == InstancePhase::playing;
}

// True when `first` comes before `second` in the order of the voice choice.
bool ranks_before(const VoiceRank& first, const VoiceRank& second) noexcept {
    if (first.priority != second.priority) {
        return first.priority > second.priority;
    }
    if (first.loudness != second.loudness) {
        return first.loudness > second.loudness;
    }
    return first.play_number < second.play_number;
}

// Moves the first `count` of `ranks` in the order of the voice choice to the
// front, in any order.
void select_first(std::span<VoiceRank> ranks, std::size_t count) noexcept {
    if (count < ranks.size()) {
        std::nth_element(ranks.begin(), ranks.begin() + static_cast<std::ptrdiff_t>(count),
                         ranks.end(), ranks_before);
    }
}

// True for an instance of `event` that plays and does not fade out: one that
// counts for the instance limit of the event.
bool counts_for_limit(const Instance& instance, std::uint32_t event) noexcept {
    return instance.phase == InstancePhase::playing && instance.start.rules.event == event;
}

} // namespace

InstancePool::InstancePool(std::span<Instance> instances, std::span<VoiceSlot> voices,
                           std::span<VoiceRank> ranks, const VoiceLimits& limits,
                           CommandQueue& commands, SourcePool& sources,
                           std::span<const bool> paused_buses, std::uint32_t sample_rate) noexcept
    : instances_(instances), voices_(voices), ranks_(ranks), limits_(limits), commands_(&commands),
      paused_buses_(paused_buses), sources_(&sources), output_rate_(sample_rate),
      sample_rate_(sample_rate) {
    // A free list that gives the lowest index first.
    for (std::size_t index = instances_.size(); index-- > 0;) {
        instances_[index].next_free = first_free_;
        first_free_ = static_cast<std::uint32_t>(index);
    }
}

std::expected<InstancePool::PlayPlan, Error> InstancePool::plan(const PlayRules& rules,
                                                                bool needs_stream) const noexcept {
    PlayPlan plan;
    if (rules.max_instances > 0) {
        std::uint32_t playing = 0;
        for (const Instance& instance : instances_) {
            if (counts_for_limit(instance, rules.event)) {
                ++playing;
            }
        }
        if (playing >= rules.max_instances) {
            if (rules.at_limit == LimitBehavior::skip) {
                return std::unexpected(Error::instance_limit);
            }
            plan.limit_victim = limit_victim(rules);
        }
    }
    if (first_free_ == no_index || (needs_stream && fixed_count_ >= limits_.voices)) {
        return std::unexpected(Error::pool_full);
    }
    return plan;
}

std::uint64_t InstancePool::play(const PlayPlan& plan, const InstanceStart& start,
                                 const InstanceParams& params,
                                 const SourceTicket& source) noexcept {
    if (plan.limit_victim != no_index) {
        request_stop(plan.limit_victim, instances_[plan.limit_victim].start.fade_out_frames);
        instances_[plan.limit_victim].replaced = true;
    }
    const std::uint32_t index = first_free_;
    Instance& instance = instances_[index];
    first_free_ = instance.next_free;
    ++live_count_;
    instance.phase = InstancePhase::playing;
    instance.start_sent = false;
    instance.stop_requested = false;
    instance.loop_end_requested = false;
    instance.stop_fade = StopFade{};
    instance.fade_frames = 0;
    instance.voice = VoiceState::is_virtual;
    instance.chosen = false;
    instance.replaced = false;
    instance.paused = false;
    instance.sent_paused = false;
    instance.start = start;
    instance.params = params;
    instance.curve = start.curve;
    instance.values_pending = false;
    instance.place = SourcePlace();
    instance.place_changed = false;
    instance.source = source;
    instance.play_number = ++play_count_;
    fixed_count_ += has_fixed_voice(instance) ? 1U : 0U;
    fixed_decoder_count_ += has_fixed_decoder(instance) ? 1U : 0U;
    add_pending(index);
    return handle_of(index);
}

bool InstancePool::has_room_for_music(const MusicNeeds& needs, bool after_fades) const noexcept {
    MusicNeeds ends;
    if (after_fades) {
        ends.streams = sources_->closing_streams();
        for (const Instance& instance : instances_) {
            if (is_music(instance) && (instance.phase == InstancePhase::stopping ||
                                       is_opening(instance) || is_waiting(instance))) {
                ++ends.layers;
                ends.decoders += has_fixed_decoder(instance) ? 1U : 0U;
                ends.streams += is_stream(instance) ? 1U : 0U;
            }
        }
    }
    return needs.layers <= size() - live_count_ + ends.layers &&
           needs.layers <= limits_.voices - fixed_count_ + ends.layers &&
           needs.decoders <= limits_.decoders - fixed_decoder_count_ + ends.decoders &&
           needs.streams <= sources_->free_streams() + ends.streams;
}

const Instance* InstancePool::find_layer(std::uint32_t group) const noexcept {
    const auto found = std::ranges::find_if(instances_, [group](const Instance& instance) noexcept {
        return is_live(instance) && is_music(instance) && instance.start.music.group == group;
    });
    return found == instances_.end() ? nullptr : &*found;
}

const MusicPlace* InstancePool::place_of_music(std::uint32_t group) const noexcept {
    const Instance* const layer = find_layer(group);
    return layer == nullptr ? nullptr : &layer->start.music;
}

void InstancePool::set_music_start(std::uint32_t group, ChangeAt change_at) noexcept {
    if (opening_.group == group) {
        opening_.change_at = change_at;
    } else if (waiting_.group == group && waiting_.change_at != change_at) {
        waiting_.change_at = change_at;
        waiting_changed_ = true;
    }
}

void InstancePool::set_music_leave(std::uint32_t group, std::uint32_t fade_out_frames,
                                   bool plays_once) noexcept {
    changed_ = SectionStart{
        .group = group,
        .fade_out_frames = fade_out_frames,
        .plays_once = plays_once,
    };
}

bool InstancePool::send_music_changes() noexcept {
    Command command;
    if (cancelled_group_ != 0) {
        command.type = CommandType::cancel_group;
        command.group = cancelled_group_;
        if (!commands_->push(command)) {
            return false;
        }
        cancelled_group_ = 0;
    }
    if (waiting_changed_) {
        command.type = CommandType::start_group;
        command.section = waiting_;
        if (!commands_->push(command)) {
            return false;
        }
        waiting_changed_ = false;
    }
    if (changed_.group != 0) {
        command.type = CommandType::change_group;
        command.section = changed_;
        if (!commands_->push(command)) {
            return false;
        }
        changed_ = SectionStart();
    }
    return true;
}

void InstancePool::cancel_music(std::uint32_t group) noexcept {
    if (group == 0) {
        return;
    }
    if (opening_.group == group) {
        // The mixer does not start it before the last command of the opening.
        opening_ = SectionStart();
        stop_music(group, 0);
    } else if (waiting_.group == group) {
        // Stops of single layers could come right after the mixer started them:
        // only the mixer knows whether the group still waits.
        waiting_ = SectionStart();
        waiting_changed_ = false;
        cancelled_group_ = group;
        for (Instance& instance : instances_) {
            if (instance.phase == InstancePhase::playing && is_music(instance) &&
                instance.start.music.group == group) {
                instance.phase = InstancePhase::stopping;
            }
        }
    }
}

void InstancePool::take_music_state(const MusicState& state) noexcept {
    const bool started = state.started != started_group_;
    started_group_ = state.started;
    if (started && waiting_.group == started_group_) {
        waiting_ = SectionStart();
        waiting_changed_ = false;
    }
    for (Instance& instance : instances_) {
        if (is_live(instance) && is_music(instance) &&
            instance.start.music.group == started_group_) {
            instance.start.music.started = true;
        }
        if (!is_live(instance) || !is_music(instance) || instance.stop_requested ||
            instance.stop_fade.sent || is_opening(instance) || is_waiting(instance)) {
            continue;
        }
        if (instance.start.music.group != started_group_) {
            if (started && !state.followed_end && instance.phase == InstancePhase::playing) {
                instance.fade_frames = instance.start.fade_out_frames;
                instance.keeps_shorter_fade = false;
                note_stop_fade(instance);
            }
            instance.phase = InstancePhase::stopping;
        } else if (!state.plays) {
            // Its ending plays.
            instance.phase = InstancePhase::stopping;
        } else if (started) {
            // It can be one that started before the mixer took it back.
            instance.phase = InstancePhase::playing;
            instance.start_time = time_;
        }
    }
}

bool InstancePool::plays_music(std::uint32_t group) const noexcept {
    return std::ranges::any_of(instances_, [group](const Instance& instance) noexcept {
        return instance.phase == InstancePhase::playing && is_music(instance) &&
               instance.start.music.group == group;
    });
}

bool InstancePool::plays_layer(std::uint32_t group, std::uint32_t layer) const noexcept {
    return std::ranges::any_of(instances_, [&](const Instance& instance) noexcept {
        const MusicPlace& place = instance.start.music;
        return is_live(instance) && is_music(instance) && place.group == group &&
               place.layer == layer;
    });
}

bool InstancePool::hears_piece(std::uint32_t piece) const noexcept {
    for (std::size_t index = 0; index < instances_.size(); ++index) {
        const Instance& instance = instances_[index];
        const MusicPlace& place = instance.start.music;
        if (is_live(instance) && place.piece == piece && place.started &&
            voices_[index].finished.load(std::memory_order_acquire) != instance.start_number) {
            return true;
        }
    }
    return false;
}

void InstancePool::stop_music(std::uint32_t group, std::uint32_t fade_frames) noexcept {
    for (std::uint32_t index = 0; index < instances_.size(); ++index) {
        const Instance& instance = instances_[index];
        if (is_live(instance) && is_music(instance) &&
            (group == 0 || instance.start.music.group == group)) {
            stop_sooner(index, fade_frames);
        }
    }
}

bool InstancePool::waits_for_layers() const noexcept {
    return std::ranges::any_of(instances_, [&](const Instance& instance) noexcept {
        if (!is_opening(instance)) {
            return false;
        }
        return instance.phase == InstancePhase::playing
                   ? !instance.start_sent
                   : instance.phase == InstancePhase::stopping && instance.stop_requested;
    });
}

void InstancePool::send_music_start() noexcept {
    if (opening_.group == 0 || waits_for_layers()) {
        return;
    }
    // The first layer that can play tells the sample rate of the section.
    const Instance* first = nullptr;
    for (const Instance& instance : instances_) {
        if (instance.phase == InstancePhase::playing && is_opening(instance) &&
            (first == nullptr || instance.play_number < first->play_number)) {
            first = &instance;
        }
    }
    if (first == nullptr) {
        // It was stopped, or no layer can play: the music before it goes on.
        opening_ = SectionStart();
        return;
    }
    bool same_rate = true;
    for (std::uint32_t index = 0; index < instances_.size(); ++index) {
        const Instance& instance = instances_[index];
        if (instance.phase == InstancePhase::playing && is_opening(instance) &&
            instance.sound_rate != first->sound_rate) {
            sources_->note_other_layer_rate(instance.source);
            request_stop(index, 0);
            same_rate = false;
        }
    }
    Command command;
    command.type = CommandType::start_group;
    command.section = opening_;
    command.section.step = step_of(*first);
    command.section.sample_rate = first->sound_rate;
    if (!same_rate || !commands_->push(command)) {
        return;
    }
    waiting_ = command.section;
    waiting_changed_ = false;
    opening_ = SectionStart();
}

std::expected<void, Error> InstancePool::stop(std::uint64_t handle, std::uint32_t fade_frames,
                                              bool event_fade) noexcept {
    const std::expected<Instance*, Error> instance = find_changeable(handle);
    if (!instance) {
        return std::unexpected(instance.error());
    }
    request_stop(static_cast<std::uint32_t>(*instance - instances_.data()),
                 event_fade ? (*instance)->start.fade_out_frames : fade_frames);
    return {};
}

std::expected<void, Error> InstancePool::end_loop(std::uint64_t handle) noexcept {
    const std::expected<Instance*, Error> instance = find_changeable(handle);
    if (!instance) {
        return std::unexpected(instance.error());
    }
    if ((*instance)->phase == InstancePhase::stopping) {
        // The fade out ends the instance in its loop.
        return {};
    }
    (*instance)->loop_end_requested = true;
    add_pending(static_cast<std::uint32_t>(*instance - instances_.data()));
    return {};
}

std::expected<void, Error> InstancePool::set_paused(std::uint64_t handle, bool paused) noexcept {
    const std::expected<Instance*, Error> instance = find_changeable(handle);
    if (!instance) {
        return std::unexpected(instance.error());
    }
    (*instance)->paused = paused;
    add_pending(static_cast<std::uint32_t>(*instance - instances_.data()));
    return {};
}

void InstancePool::stop_buses(std::span<const bool> buses, std::uint32_t fade_frames,
                              bool event_fade) noexcept {
    for (const std::uint32_t group : {opening_.group, waiting_.group}) {
        const Instance* const layer = find_layer(group);
        if (layer != nullptr && buses[layer->start.voice.bus]) {
            cancel_music(group);
        }
    }
    for (std::uint32_t index = 0; index < instances_.size(); ++index) {
        const Instance& instance = instances_[index];
        if (!is_live(instance) || !buses[instance.start.voice.bus]) {
            continue;
        }
        stop_sooner(index, event_fade ? instance.start.fade_out_frames : fade_frames);
    }
}

std::expected<std::uint32_t, Error> InstancePool::event_of(std::uint64_t handle) noexcept {
    const std::expected<Instance*, Error> instance = find_changeable(handle);
    if (!instance) {
        return std::unexpected(instance.error());
    }
    return (*instance)->start.rules.event;
}

void InstancePool::set_param(std::uint64_t handle, std::uint32_t param, double value,
                             const CurveSource& curves) noexcept {
    const auto index = static_cast<std::uint32_t>(handle & index_mask);
    Instance& instance = instances_[index];
    ParamState& state = std::span(instance.params.values)[param];
    state.target = value;
    state.set = true;
    if (!instance.start_sent) {
        state.value = value;
        set_curve(index,
                  curves.evaluate(curves.user_data, instance.start.rules.event, instance.params));
    }
}

void InstancePool::set_place(std::uint64_t handle, const SourcePlace& place,
                             const SpatialSource& spatial) noexcept {
    const auto index = static_cast<std::uint32_t>(handle & index_mask);
    Instance& instance = instances_[index];
    instance.place = place;
    if (!instance.start.voice.spatial) {
        return;
    }
    if (instance.start_sent) {
        instance.place_changed = true;
    } else {
        set_place_values(index,
                         spatial.evaluate(spatial.user_data, instance.start.rules.event, place));
    }
}

void InstancePool::update_places(bool listener_changed, const SpatialSource& spatial) noexcept {
    for (std::size_t index = 0; index < instances_.size(); ++index) {
        Instance& instance = instances_[index];
        if (!is_live(instance) || !instance.start.voice.spatial ||
            !(listener_changed || instance.place_changed)) {
            continue;
        }
        instance.place_changed = false;
        set_place_values(
            static_cast<std::uint32_t>(index),
            spatial.evaluate(spatial.user_data, instance.start.rules.event, instance.place));
    }
}

void InstancePool::set_place_values(std::uint32_t index, const SpatialValues& values) noexcept {
    Instance& instance = instances_[index];
    VoicePlan& plan = instance.start.voice;
    if (values == plan.place) {
        return;
    }
    plan.place = values;
    apply_curve_values(plan, instance.curve);
    send_values(index);
}

void InstancePool::finish_change(std::uint32_t index, const VoicePlan& before) noexcept {
    Instance& instance = instances_[index];
    VoicePlan& plan = instance.start.voice;
    apply_curve_values(plan, instance.curve);
    if (plan.gain != before.gain || plan.place != before.place ||
        plan.play_pitch_semitones != before.play_pitch_semitones ||
        plan.low_pass_hz != before.low_pass_hz || plan.high_pass_hz != before.high_pass_hz ||
        plan.bus != instance.sent_bus) {
        send_values(index);
    }
}

bool InstancePool::uses_sound(const SoundData& data) const noexcept {
    return std::ranges::any_of(instances_, [&data](const Instance& instance) noexcept {
        return instance.phase != InstancePhase::free && instance.start.voice.sound == &data;
    });
}

void InstancePool::send_values(std::uint32_t index) noexcept {
    if (instances_[index].start_sent) {
        instances_[index].values_pending = true;
        add_pending(index);
    }
}

void InstancePool::step_params(double seconds, const CurveSource& curves) noexcept {
    for (std::size_t index = 0; index < instances_.size(); ++index) {
        Instance& instance = instances_[index];
        if (!is_live(instance) || !instance.start_sent) {
            continue;
        }
        if (step_values(instance.params, seconds)) {
            set_curve(
                static_cast<std::uint32_t>(index),
                curves.evaluate(curves.user_data, instance.start.rules.event, instance.params));
        }
    }
}

void InstancePool::set_curve(std::uint32_t index, const CurveValues& curve) noexcept {
    Instance& instance = instances_[index];
    if (curve == instance.curve) {
        return;
    }
    instance.curve = curve;
    apply_curve_values(instance.start.voice, curve);
    send_values(index);
}

std::expected<InstanceState, Error> InstancePool::state(std::uint64_t handle) const noexcept {
    const std::expected<std::uint32_t, Error> index = issued_slot(handle);
    if (!index) {
        return std::unexpected(index.error());
    }
    const Instance& instance = instances_[*index];
    if (instance.generation != static_cast<std::uint32_t>(handle >> generation_shift)) {
        return InstanceState::ended;
    }
    switch (instance.phase) {
    case InstancePhase::playing:
        // Until its start, it is not known whether it gets a voice, but on a
        // paused bus it gets none.
        return (instance.start_sent && instance.voice != VoiceState::real) ||
                       waits_for_resume(instance)
                   ? InstanceState::is_virtual
                   : InstanceState::playing;
    case InstancePhase::stopping:
        return InstanceState::stopping;
    case InstancePhase::free:
    case InstancePhase::ended:
        break;
    }
    return InstanceState::ended;
}

std::expected<double, Error> InstancePool::play_position(std::uint64_t handle) noexcept {
    return find(handle).transform([this](const Instance* instance) noexcept {
        return play_position_at(static_cast<std::uint32_t>(instance - instances_.data()));
    });
}

std::expected<FileLength, Error> InstancePool::length(std::uint64_t handle) noexcept {
    return find(handle).transform([this](const Instance* instance) noexcept {
        const SoundData* const sound = instance->start.voice.sound;
        // An event with no sound that can play still gives an instance.
        return sound != nullptr ? sources_->length(instance->source, *sound) : FileLength();
    });
}

double InstancePool::play_position_at(std::uint32_t index) const noexcept {
    const Instance& instance = instances_[index];
    if (!instance.start_sent) {
        return instance.start.voice.range.start_seconds;
    }
    constexpr auto fraction_scale = static_cast<double>(std::uint64_t{1} << position_fraction_bits);
    const std::uint64_t position = voices_[index].play_position.load(std::memory_order_relaxed);
    return static_cast<double>(position) / fraction_scale /
           static_cast<double>(instance.sound_rate);
}

void InstancePool::read_voices() noexcept {
    // Instances whose voice finished end now, also when a stop waits. A
    // command that is still in the queue for the voice comes before the next
    // start on it, so the mixer ignores it.
    for (std::size_t index = 0; index < instances_.size(); ++index) {
        Instance& instance = instances_[index];
        if (!is_live(instance) || !instance.start_sent) {
            continue;
        }
        const VoiceSlot& slot = voices_[index];
        if (instance.waits_for_line &&
            slot.released.load(std::memory_order_acquire) == instance.start_number) {
            instance.waits_for_line = false;
            instance.start_time = time_;
        }
        if (slot.finished.load(std::memory_order_acquire) == instance.start_number) {
            end_instance(static_cast<std::uint32_t>(index));
        } else if (instance.voice == VoiceState::leaving &&
                   slot.left.load(std::memory_order_acquire) == instance.leave_number) {
            // It keeps its reader memory until the choice: a sound that gets
            // a voice back now plays on with no new start.
            instance.voice = VoiceState::is_virtual;
        }
    }
}

InstancePool::RankCounts InstancePool::rank_instances(std::span<const float> bus_gains) noexcept {
    const float keep_voice = gain_of_db(keep_voice_db);
    RankCounts counts;
    kept_decoder_count_ = 0;
    for (std::size_t index = 0; index < instances_.size(); ++index) {
        Instance& instance = instances_[index];
        instance.chosen = is_live(instance) && has_fixed_voice(instance);
        kept_decoder_count_ += keeps_decoder(instance) ? 1U : 0U;
        if (!can_lose_voice(instance) || is_paused(instance)) {
            continue;
        }
        const std::uint32_t bus = instance.start.voice.bus;
        const float gain =
            voice_gain(instance.start.voice) * (bus < bus_gains.size() ? bus_gains[bus] : 1.0F);
        const float volume = gain * fade_volume(instance);
        // A fade in starts with silence, but the player will hear it.
        if ((instance.stop_fade.sent ? volume : gain) < quietest_gain) {
            continue;
        }
        // The fade out of an instance that a new one replaces plays only when
        // no other sound of its priority needs the voice, also not one that
        // starts its fade in at 0.
        const float margin = instance.voice == VoiceState::real ? keep_voice : 1.0F;
        const VoiceRank rank{
            .play_number = instance.play_number,
            .instance = static_cast<std::uint32_t>(index),
            .loudness = instance.replaced ? -1.0F : volume * margin,
            .priority = instance.start.rules.priority,
        };
        if (needs_decoder(instance.start.voice.sound->kind)) {
            // The first one that needs no decoder makes place for it.
            ranks_[counts.all] = ranks_[counts.vorbis];
            ranks_[counts.vorbis] = rank;
            ++counts.vorbis;
        } else {
            ranks_[counts.all] = rank;
        }
        ++counts.all;
    }
    return counts;
}

void InstancePool::choose_voices(std::span<const float> bus_gains) noexcept {
    const RankCounts counts = rank_instances(bus_gains);
    const std::span<VoiceRank> ranks = ranks_.first(counts.all);
    // The files with a decoder that get no reader memory stay virtual. The other
    // ones compete with all instances for the voices: so a voice goes to the
    // next instance in the order that can use it.
    const std::size_t readers =
        std::min<std::size_t>(limits_.decoders - fixed_decoder_count_, counts.vorbis);
    select_first(ranks.first(counts.vorbis), readers);
    const std::size_t left_out = counts.vorbis - readers;
    std::copy(ranks.end() -
                  static_cast<std::ptrdiff_t>(std::min(left_out, counts.all - counts.vorbis)),
              ranks.end(), ranks.begin() + static_cast<std::ptrdiff_t>(readers));
    const std::span<VoiceRank> able = ranks.first(counts.all - left_out);
    const std::size_t voices = std::min<std::size_t>(limits_.voices - fixed_count_, able.size());
    select_first(able, voices);
    for (const VoiceRank& rank : able.first(voices)) {
        Instance& instance = instances_[rank.instance];
        instance.chosen = true;
        if (instance.voice != VoiceState::real) {
            add_pending(rank.instance);
        }
    }
}

bool InstancePool::send_losers() noexcept {
    for (std::size_t index = 0; index < instances_.size(); ++index) {
        Instance& instance = instances_[index];
        // A pause comes before the change to virtual: the voice then ramps out
        // for the pause and keeps its position.
        if (is_live(instance) && instance.start_sent && instance.paused &&
            !send_pause(static_cast<std::uint32_t>(index))) {
            return false;
        }
        if (instance.chosen || !instance.start_sent || !can_lose_voice(instance)) {
            continue;
        }
        if (instance.voice == VoiceState::is_virtual && !is_paused(instance)) {
            sources_->release_decoder(instance.source);
        }
        if (instance.voice != VoiceState::real) {
            continue;
        }
        const std::uint32_t leave_number = next_number(leave_count_);
        if (!commands_->push(Command{
                .type = CommandType::make_virtual,
                .voice = static_cast<std::uint32_t>(index),
                .start_number = 0,
                .leave_number = leave_number,
                .start = VoiceStart(),
            })) {
            return false;
        }
        leave_count_ = leave_number;
        instance.leave_number = leave_number;
        instance.voice = VoiceState::leaving;
    }
    return true;
}

void InstancePool::update(double time, bool send, std::span<const float> bus_gains) noexcept {
    // With the time of the last update: a voice that started since then can be as
    // loud as after that time.
    read_voices();
    time_ = time;
    if (!send) {
        return;
    }
    // First, so that a group that the game took back has little time to start.
    if (!send_music_changes()) {
        return;
    }
    choose_voices(bus_gains);
    // The voices that go come first, so that the mixer never plays many more
    // voices than the limit.
    if (!send_losers()) {
        return;
    }
    send_pending();
    send_music_start();
}

void InstancePool::send_pending() noexcept {
    // A walk over the pending list that keeps the instances that wait.
    std::uint32_t previous = no_index;
    std::uint32_t index = first_pending_;
    while (index != no_index) {
        const PendingStep step = send_commands(index);
        if (step == PendingStep::queue_full) {
            break;
        }
        Instance& instance = instances_[index];
        const std::uint32_t next = instance.next_pending;
        if (step == PendingStep::wait) {
            previous = index;
            index = next;
            continue;
        }
        if (previous == no_index) {
            first_pending_ = next;
        } else {
            instances_[previous].next_pending = next;
        }
        if (last_pending_ == index) {
            last_pending_ = previous;
        }
        instance.in_pending = false;
        index = next;
    }
}

std::uint64_t InstancePool::step_of(const Instance& instance) const noexcept {
    return position_step(instance.sound_rate, output_rate_,
                         instance.start.voice.play_pitch_semitones);
}

VoiceStart InstancePool::voice_values(const Instance& instance) const noexcept {
    const VoicePlan& plan = instance.start.voice;
    VoiceStart values;
    values.step = step_of(instance);
    values.gain = voice_gain(plan);
    values.spatial = plan.spatial;
    values.pans = plan.place.pans;
    values.low_pass_hz = static_cast<float>(plan.low_pass_hz);
    values.high_pass_hz = static_cast<float>(plan.high_pass_hz);
    values.bus = plan.bus;
    return values;
}

bool InstancePool::take_decoder(Instance& instance) noexcept {
    return !needs_decoder(instance.start.voice.sound->kind) ||
           sources_->reserve_decoder(instance.source) ||
           (release_kept_decoder() && sources_->reserve_decoder(instance.source));
}

bool InstancePool::release_kept_decoder() noexcept {
    if (kept_decoder_count_ == 0) {
        return false;
    }
    const auto kept = std::ranges::find_if(
        instances_, [&](const Instance& instance) noexcept { return keeps_decoder(instance); });
    if (kept == instances_.end()) {
        return false;
    }
    --kept_decoder_count_;
    sources_->release_decoder(kept->source);
    return true;
}

bool InstancePool::keeps_decoder(const Instance& instance) const noexcept {
    return is_live(instance) && instance.voice == VoiceState::is_virtual &&
           instance.source.decoder != SourceTicket::none && is_paused(instance);
}

bool InstancePool::waits_for_resume(const Instance& instance) const noexcept {
    return !instance.start_sent && !is_stream(instance) && is_paused(instance);
}

InstancePool::PendingStep InstancePool::send_start(std::uint32_t index) noexcept {
    Instance& instance = instances_[index];
    const VoicePlan& plan = instance.start.voice;
    if (instance.phase == InstancePhase::stopping || plan.sound == nullptr) {
        // It never started, so it ends at once.
        end_instance(index);
        return PendingStep::done;
    }
    if (waits_for_resume(instance)) {
        return PendingStep::wait;
    }
    const bool real = instance.chosen;
    if (real && !take_decoder(instance)) {
        // The voice that loses its reader memory to this instance still
        // fades out. The sound waits for it, so that its first frames play.
        return PendingStep::wait;
    }
    // A stream opens here, on the game thread.
    const std::expected<SourceStart, Prepare> source =
        sources_->prepare(instance.source, *plan.sound, plan.range);
    if (!source) {
        if (source.error() == Prepare::wait) {
            return PendingStep::wait;
        }
        // The sound cannot play: the instance ends as one that never
        // started.
        end_instance(index);
        return PendingStep::done;
    }
    instance.sound_rate = sample_rate_of(*source);
    const std::uint32_t start_number = next_number(start_count_);
    VoiceStart start = voice_values(instance);
    start.source = *source;
    start.fade_in_frames = plan.fade_in_frames;
    start.start_at = plan.start_at;
    start.real = real;
    start.paused = instance.paused;
    // A stream reads its markers when it opens.
    start.markers = source->kind == SourceKind::stream ? source->stream->markers : plan.markers;
    start.instance = handle_of(index);
    start.event = instance.start.rules.event;
    voices_[index].virtual_step.store(start.step, std::memory_order_relaxed);
    // The voice of an earlier instance finished, so the audio thread does not
    // write its play position until this start.
    voices_[index].play_position.store(source->first_frame << position_fraction_bits,
                                       std::memory_order_relaxed);
    if (!commands_->push(Command{
            .type = CommandType::start,
            .voice = index,
            .start_number = start_number,
            .leave_number = 0,
            .start = start,
            .group = instance.start.music.group,
        })) {
        // A stream that is ready stays ready until the next update. The
        // reader memory can go to another instance by then.
        sources_->release_decoder(instance.source);
        return PendingStep::queue_full;
    }
    start_count_ = start_number;
    instance.start_number = start_number;
    instance.start_sent = true;
    instance.waits_for_line = plan.start_at != StartAt::now;
    instance.sent_paused = instance.paused;
    instance.start_time = time_;
    instance.sent_bus = plan.bus;
    instance.voice = real ? VoiceState::real : VoiceState::is_virtual;
    return PendingStep::done;
}

InstancePool::PendingStep InstancePool::send_make_real(std::uint32_t index) noexcept {
    Instance& instance = instances_[index];
    const VoicePlan& plan = instance.start.voice;
    // For the next time that it is virtual: the new pitch can come in the
    // same update as the voice.
    voices_[index].virtual_step.store(step_of(instance), std::memory_order_relaxed);
    // Only a file with a decoder has reader memory.
    const bool keeps_reader =
        !needs_decoder(plan.sound->kind) || instance.source.decoder != SourceTicket::none;
    if (!take_decoder(instance)) {
        return PendingStep::wait;
    }
    const std::expected<SourceStart, Prepare> source =
        sources_->prepare(instance.source, *plan.sound, plan.range);
    if (!source) {
        // Only a stream can fail or wait, and it is never virtual.
        return PendingStep::done;
    }
    VoiceStart start = voice_values(instance);
    start.source = *source;
    start.keeps_reader = keeps_reader;
    if (!commands_->push(Command{
            .type = CommandType::make_real,
            .voice = index,
            .start_number = 0,
            .leave_number = 0,
            .start = start,
        })) {
        if (instance.voice == VoiceState::is_virtual) {
            sources_->release_decoder(instance.source);
        }
        return PendingStep::queue_full;
    }
    instance.voice = VoiceState::real;
    instance.sent_bus = plan.bus;
    instance.values_pending = false;
    return PendingStep::done;
}

InstancePool::PendingStep InstancePool::send_voice_values(std::uint32_t index) noexcept {
    Instance& instance = instances_[index];
    voices_[index].virtual_step.store(step_of(instance), std::memory_order_relaxed);
    // A voice that fades out still plays, and its position must be exact. A
    // virtual one stops while its bus is paused.
    const bool send =
        instance.voice != VoiceState::is_virtual || instance.sent_bus != instance.start.voice.bus;
    if (send && !commands_->push(Command{
                    .type = CommandType::set_values,
                    .voice = index,
                    .start_number = 0,
                    .leave_number = 0,
                    .start = voice_values(instance),
                })) {
        return PendingStep::queue_full;
    }
    instance.sent_bus = instance.start.voice.bus;
    instance.values_pending = false;
    return PendingStep::done;
}

bool InstancePool::send_pause(std::uint32_t index) noexcept {
    Instance& instance = instances_[index];
    if (instance.paused == instance.sent_paused) {
        return true;
    }
    if (!commands_->push(Command{
            .type = CommandType::set_voice_paused,
            .voice = index,
            .start_number = 0,
            .leave_number = 0,
            .start = VoiceStart(),
            .fade_frames = 0,
            .graph = nullptr,
            .bus = 0,
            .paused = instance.paused,
        })) {
        return false;
    }
    instance.sent_paused = instance.paused;
    return true;
}

InstancePool::PendingStep InstancePool::send_commands(std::uint32_t index) noexcept {
    Instance& instance = instances_[index];
    if (!is_live(instance)) {
        // It ended.
        return PendingStep::done;
    }
    if (!instance.start_sent) {
        const PendingStep started = send_start(index);
        if (started != PendingStep::done || !is_live(instance)) {
            return started;
        }
    }
    if (instance.loop_end_requested) {
        Command command;
        const VoicePlan& plan = instance.start.voice;
        const auto fade_frames = [&plan](double rate) noexcept {
            return static_cast<std::uint32_t>(std::llround(plan.loop_exit_fade_seconds * rate));
        };
        command.type = CommandType::end_loop;
        command.voice = index;
        command.exits_now = plan.loop_exit == LoopExit::now;
        command.cross_frames = fade_frames(instance.sound_rate);
        command.fade_frames = fade_frames(sample_rate_);
        if (!commands_->push(command)) {
            return PendingStep::queue_full;
        }
        instance.loop_end_requested = false;
    }
    if (instance.stop_requested) {
        if (!commands_->push(
                stop_command(index, instance.fade_frames, instance.keeps_shorter_fade))) {
            return PendingStep::queue_full;
        }
        instance.stop_requested = false;
        note_stop_fade(instance);
    }
    PendingStep step = PendingStep::done;
    if (instance.chosen && instance.voice != VoiceState::real) {
        step = send_make_real(index);
    }
    if (step != PendingStep::queue_full && instance.values_pending) {
        // While it waits for reader memory, its position still moves on.
        const PendingStep sent = send_voice_values(index);
        step = sent == PendingStep::done ? step : sent;
    }
    // A resume comes last: the voice is real again before it moves on, and a
    // stop still finds a paused voice, which it ends at once.
    if (step != PendingStep::queue_full && !send_pause(index)) {
        step = PendingStep::queue_full;
    }
    return step;
}

std::expected<Instance*, Error> InstancePool::find(std::uint64_t handle) noexcept {
    const std::expected<std::uint32_t, Error> index = issued_slot(handle);
    if (!index) {
        return std::unexpected(index.error());
    }
    Instance& instance = instances_[*index];
    if (!is_live(instance) ||
        instance.generation != static_cast<std::uint32_t>(handle >> generation_shift)) {
        return std::unexpected(Error::stale_handle);
    }
    return &instance;
}

std::expected<Instance*, Error> InstancePool::find_changeable(std::uint64_t handle) noexcept {
    const std::expected<Instance*, Error> instance = find(handle);
    if (instance && is_music(**instance)) {
        return std::unexpected(Error::invalid_argument);
    }
    return instance;
}

std::expected<std::uint32_t, Error> InstancePool::issued_slot(std::uint64_t handle) const noexcept {
    const std::uint64_t index = handle & index_mask;
    const auto generation = static_cast<std::uint32_t>(handle >> generation_shift);
    if (generation == 0 || index >= instances_.size()) {
        return std::unexpected(Error::invalid_argument);
    }
    // The generation of a slot counts up at each end, so the generations
    // that plays gave are the ones below it, and its own while the slot is
    // in use. A slot that is used 2^32 times wraps; its old handles then
    // give this error too.
    const Instance& instance = instances_[index];
    if (generation > instance.generation ||
        (generation == instance.generation && instance.phase == InstancePhase::free)) {
        return std::unexpected(Error::invalid_argument);
    }
    return static_cast<std::uint32_t>(index);
}

std::uint64_t InstancePool::handle_of(std::uint32_t index) const noexcept {
    return (std::uint64_t{instances_[index].generation} << generation_shift) | index;
}

std::uint32_t InstancePool::limit_victim(const PlayRules& rules) const noexcept {
    std::uint32_t victim = no_index;
    float victim_loudness = 0.0F;
    for (std::size_t index = 0; index < instances_.size(); ++index) {
        const Instance& instance = instances_[index];
        if (!counts_for_limit(instance, rules.event)) {
            continue;
        }
        const float level = loudness(instance);
        const bool better =
            victim == no_index ||
            (rules.at_limit == LimitBehavior::stop_quietest && level < victim_loudness) ||
            ((rules.at_limit != LimitBehavior::stop_quietest || level == victim_loudness) &&
             instance.play_number < instances_[victim].play_number);
        if (better) {
            victim = static_cast<std::uint32_t>(index);
            victim_loudness = level;
        }
    }
    return victim;
}

InstancePool::DebugValues
InstancePool::debug_values(std::uint32_t index, std::span<const float> bus_gains) const noexcept {
    const Instance& instance = instances_[index];
    DebugValues values{.handle = handle_of(index)};
    values.state = state(values.handle).value_or(InstanceState::ended);
    if (!is_paused(instance)) {
        const std::uint32_t bus = instance.start.voice.bus;
        values.loudness = voice_gain(instance.start.voice) *
                          (bus < bus_gains.size() ? bus_gains[bus] : 1.0F) * fade_volume(instance);
    }
    return values;
}

float InstancePool::loudness(const Instance& instance) const noexcept {
    // An instance on a paused bus makes no sound.
    if (is_paused(instance)) {
        return 0.0F;
    }
    return voice_gain(instance.start.voice) * fade_volume(instance);
}

bool InstancePool::is_paused(const Instance& instance) const noexcept {
    const std::uint32_t bus = instance.start.voice.bus;
    return instance.paused || (bus < paused_buses_.size() && paused_buses_[bus]);
}

void InstancePool::find_playing_buses(std::span<bool> playing,
                                      std::span<const float> bus_gains) const noexcept {
    std::ranges::fill(playing, false);
    // With no music before it, a section that waits starts with the next block,
    // and a sound that waits for a line too.
    const bool music_plays = plays_music(started_group_);
    for (const Instance& instance : instances_) {
        if (instance.phase == InstancePhase::playing && instance.start_sent &&
            instance.voice == VoiceState::real && !is_opening(instance) &&
            !(music_plays && (is_waiting(instance) || instance.waits_for_line)) &&
            !is_paused(instance) && bus_gains[instance.start.voice.bus] >= quietest_gain) {
            playing[instance.start.voice.bus] = true;
        }
    }
}

float InstancePool::fade_volume(const Instance& instance) const noexcept {
    if (instance.phase == InstancePhase::stopping && instance.stop_requested &&
        instance.fade_frames == 0) {
        // It stops at once at the next update.
        return 0.0F;
    }
    return mixer_fade_volume(instance);
}

float InstancePool::mixer_fade_volume(const Instance& instance) const noexcept {
    const StopFade& stop = instance.stop_fade;
    if (stop.sent) {
        if (stop.seconds <= 0.0) {
            return 0.0F;
        }
        const double left = 1.0 - ((time_ - stop.time) / stop.seconds);
        return stop.volume * static_cast<float>(std::max(left, 0.0));
    }
    const std::uint32_t fade_in_frames = instance.start.voice.fade_in_frames;
    if (fade_in_frames == 0) {
        return 1.0F;
    }
    if (!instance.start_sent || instance.waits_for_line) {
        return 0.0F;
    }
    const double fade_in_seconds = fade_in_frames / sample_rate_;
    return static_cast<float>(std::min((time_ - instance.start_time) / fade_in_seconds, 1.0));
}

void InstancePool::request_stop(std::uint32_t index, std::uint32_t fade_frames) noexcept {
    Instance& instance = instances_[index];
    instance.phase = InstancePhase::stopping;
    instance.stop_requested = true;
    instance.fade_frames = fade_frames;
    instance.keeps_shorter_fade = false;
    add_pending(index);
}

void InstancePool::stop_sooner(std::uint32_t index, std::uint32_t fade_frames) noexcept {
    Instance& instance = instances_[index];
    if (instance.stop_requested) {
        instance.fade_frames = std::min(instance.fade_frames, fade_frames);
        return;
    }
    // Only the mixer knows how much of a fade out is left: the game time can
    // stand or run at another speed.
    request_stop(index, fade_frames);
    instance.keeps_shorter_fade = true;
}

void InstancePool::note_stop_fade(Instance& instance) const noexcept {
    const StopFade& stop = instance.stop_fade;
    const double seconds = instance.fade_frames / sample_rate_;
    if (instance.keeps_shorter_fade && stop.sent && stop.time + stop.seconds <= time_ + seconds) {
        return;
    }
    // The fade starts in the mixer now, so the game thread counts it from here
    // too.
    instance.stop_fade = StopFade{
        .sent = true,
        .time = time_,
        .volume = mixer_fade_volume(instance),
        .seconds = seconds,
    };
}

void InstancePool::add_pending(std::uint32_t index) noexcept {
    Instance& instance = instances_[index];
    if (instance.in_pending) {
        return;
    }
    instance.in_pending = true;
    instance.next_pending = no_index;
    if (first_pending_ == no_index) {
        first_pending_ = index;
    } else {
        instances_[last_pending_].next_pending = index;
    }
    last_pending_ = index;
}

void InstancePool::end_instance(std::uint32_t index) noexcept {
    Instance& instance = instances_[index];
    fixed_count_ -= has_fixed_voice(instance) ? 1U : 0U;
    fixed_decoder_count_ -= has_fixed_decoder(instance) ? 1U : 0U;
    sources_->release(instance.source);
    instance.source = SourceTicket{};
    instance.phase = InstancePhase::ended;
}

std::uint32_t InstancePool::voice_count() const noexcept {
    return static_cast<std::uint32_t>(
        std::ranges::count_if(instances_, [](const Instance& instance) {
            return instance.phase != InstancePhase::free &&
                   instance.voice != VoiceState::is_virtual;
        }));
}

void InstancePool::free_instance(std::uint32_t index) noexcept {
    Instance& instance = instances_[index];
    --live_count_;
    instance.phase = InstancePhase::free;
    instance.start = InstanceStart{};
    // Skip 0 when the count wraps, so that no handle is 0.
    ++instance.generation;
    if (instance.generation == 0) {
        instance.generation = 1;
    }
    instance.next_free = first_free_;
    first_free_ = index;
}

} // namespace rakit::audio
