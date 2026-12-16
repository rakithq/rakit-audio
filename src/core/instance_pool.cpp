#include "core/instance_pool.hpp"

#include "core/command_queue.hpp"
#include "core/error.hpp"
#include "core/event_settings.hpp"
#include "core/mixer.hpp"
#include "core/panner.hpp"
#include "core/parameters.hpp"
#include "core/play_values.hpp"
#include "core/source_pool.hpp"
#include "core/voice_source.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

namespace rakit::audio {
namespace {

constexpr unsigned generation_shift = 32;
constexpr std::uint64_t index_mask = 0xFFFFFFFFU;

bool is_live(const Instance& instance) noexcept {
    return instance.phase == InstancePhase::playing || instance.phase == InstancePhase::stopping;
}

// The command that fades `voice` out over `fade_frames` frames, then stops
// it.
Command stop_command(std::uint32_t voice, std::uint32_t fade_frames) noexcept {
    return Command{
        .type = CommandType::stop,
        .voice = voice,
        .start_number = 0,
        .start = VoiceStart(),
        .fade_frames = fade_frames,
    };
}

// The volume of the voice of `plan`: its own gain, and the distance and the
// cone of a 3D voice.
float voice_gain(const VoicePlan& plan) noexcept {
    return plan.gain * static_cast<float>(plan.place.gain);
}

// True for an instance of `event` that plays and does not fade out: one that
// counts for the instance limit of the event.
bool counts_for_limit(const Instance& instance, std::uint32_t event) noexcept {
    return instance.phase == InstancePhase::playing && instance.start.rules.event == event;
}

} // namespace

InstancePool::InstancePool(std::span<Instance> instances, std::span<VoiceSlot> voices,
                           std::span<std::uint32_t> free_voices, CommandQueue& commands,
                           SourcePool& sources, std::span<const bool> paused_buses,
                           std::uint32_t sample_rate) noexcept
    : instances_(instances), voices_(voices), free_voices_(free_voices), commands_(&commands),
      paused_buses_(paused_buses), sources_(&sources), output_rate_(sample_rate),
      sample_rate_(sample_rate) {
    // Free lists that give the lowest index first.
    for (std::size_t index = instances_.size(); index-- > 0;) {
        instances_[index].next_free = first_free_;
        first_free_ = static_cast<std::uint32_t>(index);
    }
    for (std::size_t index = voices_.size(); index-- > 0;) {
        free_voices_[free_voice_count_++] = static_cast<std::uint32_t>(index);
    }
}

std::expected<InstancePool::PlayPlan, Error> InstancePool::plan(const PlayRules& rules,
                                                                bool needs_voice) const noexcept {
    PlayPlan plan{.limit_victim = no_index, .voice_victim = no_index, .needs_voice = needs_voice};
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
    if (first_free_ == no_index) {
        return std::unexpected(Error::pool_full);
    }
    if (needs_voice && free_voice_count_ == 0) {
        // A voice of a lower priority comes first when the limit stops no
        // instance with a voice. It also comes first when that instance has
        // a fade out, so that the fade can play. When that instance has no
        // fade out, or its bus is paused (the fade would make no sound), or
        // no lower priority has a voice, it gives its voice at once.
        const bool victim_has_voice =
            plan.limit_victim != no_index && instances_[plan.limit_victim].voice != no_index;
        const bool victim_fade_plays = victim_has_voice &&
                                       instances_[plan.limit_victim].start.fade_out_frames > 0 &&
                                       !is_paused(instances_[plan.limit_victim]);
        if (!victim_has_voice || victim_fade_plays) {
            plan.voice_victim = voice_victim(rules.priority);
        }
        if (plan.voice_victim == no_index && victim_has_voice) {
            plan.voice_victim = plan.limit_victim;
        }
        if (plan.voice_victim == no_index) {
            return std::unexpected(Error::pool_full);
        }
    }
    return plan;
}

std::uint64_t InstancePool::play(const PlayPlan& plan, const InstanceStart& start,
                                 const InstanceParams& params,
                                 const SourceTicket& source) noexcept {
    std::uint32_t voice = no_index;
    bool voice_busy = false;
    if (plan.voice_victim != no_index) {
        // The new start command on the voice replaces the sound of the
        // victim; a command for the victim that is still in the queue comes
        // first.
        const Instance& victim = instances_[plan.voice_victim];
        voice = victim.voice;
        voice_busy = victim.start_sent || victim.voice_busy;
        // The mixer can still play the sound of the victim, until the start
        // of the new instance on the voice: its decoder and stream wait for
        // that start.
        end_instance(plan.voice_victim, false);
    } else if (plan.needs_voice) {
        voice = free_voices_[--free_voice_count_];
    }
    if (plan.limit_victim != no_index && plan.limit_victim != plan.voice_victim) {
        request_stop(plan.limit_victim, instances_[plan.limit_victim].start.fade_out_frames);
    }
    const std::uint32_t index = first_free_;
    Instance& instance = instances_[index];
    first_free_ = instance.next_free;
    instance.phase = InstancePhase::playing;
    instance.start_sent = false;
    instance.stop_requested = false;
    instance.stop_fade = StopFade{};
    instance.fade_frames = 0;
    instance.voice = voice;
    instance.voice_busy = voice_busy;
    instance.start = start;
    instance.params = params;
    instance.curve = start.curve;
    instance.values_pending = false;
    instance.place = SourcePlace();
    instance.place_changed = false;
    instance.source = source;
    instance.play_number = ++play_count_;
    add_pending(index);
    return handle_of(index);
}

std::expected<void, Error> InstancePool::stop(std::uint64_t handle, std::uint32_t fade_frames,
                                              bool event_fade) noexcept {
    const std::expected<Instance*, Error> instance = find(handle);
    if (!instance) {
        return std::unexpected(instance.error());
    }
    request_stop(static_cast<std::uint32_t>(*instance - instances_.data()),
                 event_fade ? (*instance)->start.fade_out_frames : fade_frames);
    return {};
}

std::expected<std::uint32_t, Error> InstancePool::event_of(std::uint64_t handle) noexcept {
    const std::expected<Instance*, Error> instance = find(handle);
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
        bool moved = false;
        for (ParamState& state : std::span(instance.params.values).first(instance.params.count)) {
            if (state.value == state.target) {
                continue;
            }
            moved = true;
            const double step = state.speed * seconds;
            if (state.speed == 0.0 || std::abs(state.target - state.value) <= step) {
                state.value = state.target;
            } else {
                state.value += state.target > state.value ? step : -step;
            }
        }
        if (moved) {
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
        return InstanceState::playing;
    case InstancePhase::stopping:
        return InstanceState::stopping;
    case InstancePhase::free:
    case InstancePhase::ended:
        break;
    }
    return InstanceState::ended;
}

void InstancePool::update(double time, bool send) noexcept {
    time_ = time;
    // Instances whose voice finished end now, also when a stop waits. A
    // command that is still in the queue for the voice comes before each
    // later start on it, so the mixer ignores it.
    for (std::size_t index = 0; index < instances_.size(); ++index) {
        const Instance& instance = instances_[index];
        if (is_live(instance) && instance.start_sent && instance.voice != no_index &&
            voices_[instance.voice].finished.load(std::memory_order_acquire) ==
                instance.start_number) {
            end_instance(static_cast<std::uint32_t>(index), true);
        }
    }
    // A walk over the pending list that keeps the instances that wait.
    std::uint32_t previous = no_index;
    std::uint32_t index = first_pending_;
    while (send && index != no_index) {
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

bool InstancePool::stop_borrowed_voice(Instance& instance) noexcept {
    if (!instance.voice_busy) {
        return true;
    }
    if (!commands_->push(stop_command(instance.voice, 0))) {
        return false;
    }
    instance.voice_busy = false;
    return true;
}

InstancePool::PendingStep InstancePool::send_start(std::uint32_t index) noexcept {
    Instance& instance = instances_[index];
    if (instance.phase == InstancePhase::stopping || instance.voice == no_index) {
        // It never started, so it ends at once.
        if (!stop_borrowed_voice(instance)) {
            return PendingStep::queue_full;
        }
        end_instance(index, true);
        return PendingStep::done;
    }
    // The decoder or the stream opens here, on the game thread.
    const VoicePlan& plan = instance.start.voice;
    const std::expected<SourceStart, Prepare> source =
        sources_->prepare(instance.source, *plan.sound, plan.loop);
    if (!source) {
        // The sound of the instance that gave its voice stops now: that
        // instance ended, so it must not play while a stream waits.
        if (!stop_borrowed_voice(instance)) {
            return PendingStep::queue_full;
        }
        if (source.error() == Prepare::wait) {
            return PendingStep::wait;
        }
        // The sound cannot play: the instance ends as one that never
        // started.
        end_instance(index, true);
        return PendingStep::done;
    }
    const std::uint32_t start_number = start_count_ == 0xFFFFFFFFU ? 1 : start_count_ + 1;
    if (!commands_->push(Command{
            .type = CommandType::start,
            .voice = instance.voice,
            .start_number = start_number,
            .start =
                VoiceStart{
                    .source = *source,
                    .step = position_step(sample_rate_of(*source), output_rate_,
                                          plan.play_pitch_semitones),
                    .gain = voice_gain(plan),
                    .spatial = plan.spatial,
                    .pans = plan.place.pans,
                    .low_pass_hz = static_cast<float>(plan.low_pass_hz),
                    .high_pass_hz = static_cast<float>(plan.high_pass_hz),
                    .fade_in_frames = plan.fade_in_frames,
                    .loop = plan.loop,
                    .bus = plan.bus,
                    // A stream reads its markers when it opens.
                    .markers =
                        source->kind == SourceKind::stream ? source->stream->markers : plan.markers,
                    .instance = handle_of(index),
                    .event = instance.start.rules.event,
                },
            .fade_frames = 0,
            .graph = nullptr,
            .bus = 0,
            .paused = false,
        })) {
        // A source that is ready stays ready until the next update.
        return PendingStep::queue_full;
    }
    start_count_ = start_number;
    instance.sound_rate = sample_rate_of(*source);
    instance.start_number = start_number;
    instance.start_sent = true;
    instance.start_time = time_;
    return PendingStep::done;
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
    if (instance.stop_requested) {
        if (!commands_->push(stop_command(instance.voice, instance.fade_frames))) {
            return PendingStep::queue_full;
        }
        instance.stop_requested = false;
        // The fade starts in the mixer now, from the volume of the mixer at
        // this time, so the game thread counts it from here too.
        instance.stop_fade = StopFade{
            .sent = true,
            .time = time_,
            .volume = mixer_fade_volume(instance),
            .seconds = instance.fade_frames / sample_rate_,
        };
    }
    if (instance.values_pending) {
        const VoicePlan& plan = instance.start.voice;
        if (!commands_->push(Command{
                .type = CommandType::set_values,
                .voice = instance.voice,
                .start_number = instance.start_number,
                .start =
                    VoiceStart{
                        .source = SourceStart(),
                        .step = position_step(instance.sound_rate, output_rate_,
                                              plan.play_pitch_semitones),
                        .gain = voice_gain(plan),
                        .spatial = plan.spatial,
                        .pans = plan.place.pans,
                        .low_pass_hz = static_cast<float>(plan.low_pass_hz),
                        .high_pass_hz = static_cast<float>(plan.high_pass_hz),
                        .fade_in_frames = 0,
                        .loop = false,
                        .bus = 0,
                        .markers = {},
                        .instance = 0,
                        .event = 0,
                    },
                .fade_frames = 0,
                .graph = nullptr,
                .bus = 0,
                .paused = false,
            })) {
            return PendingStep::queue_full;
        }
        instance.values_pending = false;
    }
    return PendingStep::done;
}

bool InstancePool::ended_notified(std::uint64_t handle) const noexcept {
    const std::expected<std::uint32_t, Error> index = issued_slot(handle);
    return index &&
           instances_[*index].generation != static_cast<std::uint32_t>(handle >> generation_shift);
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

std::uint32_t InstancePool::voice_victim(std::uint8_t priority) const noexcept {
    std::uint32_t victim = no_index;
    float victim_loudness = 0.0F;
    for (std::size_t index = 0; index < instances_.size(); ++index) {
        const Instance& instance = instances_[index];
        if (!is_live(instance) || instance.voice == no_index ||
            instance.start.rules.priority >= priority) {
            continue;
        }
        const float level = loudness(instance);
        bool better = victim == no_index;
        if (!better) {
            const Instance& current = instances_[victim];
            if (instance.start.rules.priority != current.start.rules.priority) {
                better = instance.start.rules.priority < current.start.rules.priority;
            } else if (level != victim_loudness) {
                better = level < victim_loudness;
            } else {
                better = instance.play_number < current.play_number;
            }
        }
        if (better) {
            victim = static_cast<std::uint32_t>(index);
            victim_loudness = level;
        }
    }
    return victim;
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
    return bus < paused_buses_.size() && paused_buses_[bus];
}

void InstancePool::find_playing_buses(std::span<bool> playing) const noexcept {
    std::ranges::fill(playing, false);
    for (const Instance& instance : instances_) {
        if (instance.phase == InstancePhase::playing && instance.start_sent &&
            instance.voice != no_index && !is_paused(instance)) {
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
    if (!instance.start_sent) {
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
    add_pending(index);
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

void InstancePool::end_instance(std::uint32_t index, bool voice_done) noexcept {
    Instance& instance = instances_[index];
    if (instance.start_sent && !voice_done) {
        sources_->retire(instance.source, instance.voice, instance.start_number);
    } else {
        sources_->release(instance.source);
    }
    instance.source = SourceTicket{};
    if (instance.voice != no_index && voice_done) {
        free_voice(instance.voice);
    }
    instance.voice = no_index;
    instance.phase = InstancePhase::ended;
}

void InstancePool::free_instance(std::uint32_t index) noexcept {
    Instance& instance = instances_[index];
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

void InstancePool::free_voice(std::uint32_t voice) noexcept {
    free_voices_[free_voice_count_++] = voice;
}

} // namespace rakit::audio
