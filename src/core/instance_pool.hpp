#pragma once

#include "core/command_queue.hpp"
#include "core/decibels.hpp"
#include "core/error.hpp"
#include "core/event_settings.hpp"
#include "core/loop_points.hpp"
#include "core/markers.hpp"
#include "core/mixer.hpp"
#include "core/music_settings.hpp"
#include "core/music_timeline.hpp"
#include "core/panner.hpp"
#include "core/parameters.hpp"
#include "core/source_pool.hpp"
#include "core/voice_source.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

namespace rakit::audio {

// The rules of an event for a new instance: its priority and its instance
// limit.
struct PlayRules {
    std::uint32_t event = 0;
    std::uint8_t priority = default_priority;
    std::uint32_t max_instances = 0;
    LimitBehavior at_limit = LimitBehavior::skip;
};

// How the voice of a new instance plays its sound, as the game thread plans
// it at the play. The step of a stream is known only after its header, so
// the update makes the VoiceStart of the mixer from this.
struct VoicePlan {
    // Null for an event with no sound.
    const SoundData* sound = nullptr;
    // The marker points that the voice gives notifications for.
    std::span<const MarkerPoint> markers;
    // The random volume and pitch of the instance, and their places in the
    // ranges of the event (PlayValues), which stay when the ranges change.
    double volume_db = 0.0;
    double pitch_semitones = 0.0;
    double volume_place = 0.0;
    double pitch_place = 0.0;
    // What the voice plays: the random values plus the values of the
    // curves, each inside the limits of its event key, and the cutoffs of
    // the curves (0 for no filter).
    float gain = 1.0F;
    double play_pitch_semitones = 0.0;
    double low_pass_hz = 0.0;
    double high_pass_hz = 0.0;
    std::uint32_t fade_in_frames = 0;
    PlayRange range;
    LoopExit loop_exit = LoopExit::pass_end;
    // The voice waits for this line of the music.
    StartAt start_at = StartAt::now;
    double loop_exit_fade_seconds = 0.0;
    // The index of the bus of the voice in the bus graph.
    std::uint32_t bus = 0;
    // The voice of a 3D event, and the values of its place.
    bool spatial = false;
    SpatialValues place;
};

// Sets the values that the voice of `plan` plays from its random values, the
// curve values `curve` and the Doppler pitch of its place.
inline void apply_curve_values(VoicePlan& plan, const CurveValues& curve) noexcept {
    plan.gain =
        gain_of_db(std::clamp(plan.volume_db + curve.volume_db, min_volume_db, max_volume_db));
    plan.play_pitch_semitones =
        std::clamp(plan.pitch_semitones + curve.pitch_semitones + plan.place.doppler_semitones,
                   min_pitch_semitones, max_pitch_semitones);
    plan.low_pass_hz = curve.low_pass_hz;
    plan.high_pass_hz = curve.high_pass_hz;
}

// Gives the curve values of an event for the parameter values of an
// instance: the curves of the event store, on the game thread.
struct CurveSource {
    void* user_data = nullptr;
    CurveValues (*evaluate)(void* user_data, std::uint32_t event,
                            const InstanceParams& params) noexcept = nullptr;
};

// Gives the values of the place of an instance of an event: the 3D
// settings of the event store and the listener of the context, on the game
// thread.
struct SpatialSource {
    void* user_data = nullptr;
    SpatialValues (*evaluate)(void* user_data, std::uint32_t event,
                              const SourcePlace& place) noexcept = nullptr;
};

// The place of an instance in the music: a layer of a section.
struct MusicPlace {
    // The number of the play of the section, or 0 for an instance of an event
    // or of a file by its path.
    // The layers with one number start on the same frame.
    std::uint32_t group = 0;
    // The ids of the piece and of the section.
    std::uint32_t piece = 0;
    std::uint32_t section = 0;
    // The hash (hash_name()) of the bus name of the piece at the start: the
    // piece can get another bus name while it plays.
    std::uint64_t bus_name_hash = 0;
    // The layer: its index in its section, or `no_layer` after a reload that
    // took it away, and the hash of the path of the sound file that it plays.
    std::uint32_t layer = no_layer;
    std::uint64_t sound_hash = 0;
    // The mixer started the group: the player heard it.
    bool started = false;
};

// All that a new instance needs. An instance of the music and one of a file by
// its path have the event 0, which is never the id of an event.
struct InstanceStart {
    PlayRules rules;
    VoicePlan voice;
    // The fade out of the event, for a stop with the fade of the event and
    // for a stop by the instance limit.
    std::uint32_t fade_out_frames = 0;
    // The curve values of the start parameter values, which `voice` uses.
    CurveValues curve;
    MusicPlace music;
};

// The fade out of the last stop command of an instance, as the game thread
// knows it.
struct StopFade {
    // A stop command went to the mixer.
    bool sent = false;
    // The game time when it went, the fade volume at that time, and the
    // fade time.
    double time = 0.0;
    float volume = 1.0F;
    double seconds = 0.0;
};

// The state of an instance on the game thread.
enum class InstancePhase : std::uint8_t {
    // The slot has no instance.
    free,
    // The instance plays, or starts at the next update.
    playing,
    // The instance fades out after a stop.
    stopping,
    // The instance ended. Its "ended" notification waits for the next
    // update, which then frees the slot.
    ended,
};

// Whether an instance has a real voice, as the game thread knows it.
enum class VoiceState : std::uint8_t {
    // Its voice is virtual: it makes no sound.
    is_virtual,
    real,
    // The command that makes its voice virtual went to the mixer, which can
    // still use the reader memory of the instance.
    leaving,
};

// One event instance. Only the game thread reads or writes it. The voice of
// an instance has the same index as the instance.
struct Instance {
    // Counts the uses of this slot, so that a handle of an earlier use is
    // stale. Never 0, so that no handle is 0.
    std::uint32_t generation = 1;
    InstancePhase phase = InstancePhase::free;
    // The start command went to the mixer.
    bool start_sent = false;
    // Its voice in the mixer waits for a line of the music.
    bool waits_for_line = false;
    // A stop command waits for the next update, with this fade.
    bool stop_requested = false;
    std::uint32_t fade_frames = 0;
    // The stop that waits does not make a fade out longer that runs already.
    bool keeps_shorter_fade = false;
    // The end of the loop waits for the next update.
    bool loop_end_requested = false;
    bool in_pending = false;
    std::uint32_t next_pending = 0;
    VoiceState voice = VoiceState::is_virtual;
    // The last choice gave the instance a real voice.
    bool chosen = false;
    // The instance limit stopped the instance for a new one: the new one
    // comes first in the voice choice.
    bool replaced = false;
    // The game paused the instance itself, apart from its bus, and the pause
    // that the mixer knows.
    bool paused = false;
    bool sent_paused = false;
    // The number of the last command that made its voice virtual.
    std::uint32_t leave_number = 0;
    // The number of the start command of the voice.
    std::uint32_t start_number = 0;
    // The value of `sent_bus` after a reload of the mix, whose next change
    // command always goes.
    static constexpr std::uint32_t unknown_bus = 0xFFFFFFFFU;
    // The bus of the voice that the mixer knows, after the start command.
    std::uint32_t sent_bus = 0;
    // The decoder and stream slots of the sound.
    SourceTicket source;
    InstanceStart start;
    // Counts the plays, so that a lower number is an older instance.
    std::uint64_t play_number = 0;
    // The game time when the start command went, or when the wait for a line of
    // the music ended.
    double start_time = 0.0;
    // The fade out of the last stop command that went.
    StopFade stop_fade;
    // The game parameter values, and the values of the curves for them.
    InstanceParams params;
    CurveValues curve;
    // New curve values wait for the next update.
    bool values_pending = false;
    // The place of the instance, and a change of it that waits for the next
    // update.
    SourcePlace place;
    bool place_changed = false;
    // The sample rate of the sound, after the start command.
    std::uint32_t sound_rate = 0;
    // The next free slot, while this one is free.
    std::uint32_t next_free = 0;
};

// True for a layer of the music. The game does not know it.
[[nodiscard]] inline bool is_music(const Instance& instance) noexcept {
    return instance.start.music.group != 0;
}

// True for an instance that plays or fades out after a stop.
[[nodiscard]] inline bool is_live(const Instance& instance) noexcept {
    return instance.phase == InstancePhase::playing || instance.phase == InstancePhase::stopping;
}

// The state of an instance for the C API.
enum class InstanceState : std::uint8_t {
    ended,
    playing,
    is_virtual,
    stopping,
};

// The place of an instance in the order of the voice choice: work memory of
// InstancePool::update().
struct VoiceRank {
    std::uint64_t play_number = 0;
    std::uint32_t instance = 0;
    float loudness = 0.0F;
    std::uint8_t priority = 0;
};

// The most real voices: in all, and of files in memory with a decoder, which
// need reader memory.
struct VoiceLimits {
    std::uint32_t voices = 0;
    std::uint32_t decoders = 0;
};

// The event instances and the voices that they use, on the game thread. Play
// and stop change only this state; update() chooses the instances that get
// the real voices, and sends the changes to the mixer through the command
// queue.
class InstancePool {
  public:
    // The value of an index that names nothing.
    static constexpr std::uint32_t no_index = 0xFFFFFFFFU;

    // What a play must do before its instance can start: which instance the
    // instance limit stops.
    struct PlayPlan {
        std::uint32_t limit_victim = no_index;
    };

    // `voices` and the work memory `ranks` have one entry for each instance.
    // `paused_buses` tells for each bus index whether the game paused the
    // bus or a parent (Mix::paused_buses()). `sample_rate` is the rate of the
    // output, for the fade times and the steps.
    InstancePool(std::span<Instance> instances, std::span<VoiceSlot> voices,
                 std::span<VoiceRank> ranks, const VoiceLimits& limits, CommandQueue& commands,
                 SourcePool& sources, std::span<const bool> paused_buses,
                 std::uint32_t sample_rate) noexcept;

    // Checks that a new instance with `rules` can start, and plans the
    // stop that it needs. Changes nothing. Gives Error::instance_limit
    // when the event is at its limit and skips new instances, and
    // Error::pool_full when no instance is free, or when the instance may
    // need a stream and the other streams have all voices.
    [[nodiscard]] std::expected<PlayPlan, Error> plan(const PlayRules& rules,
                                                      bool needs_stream) const noexcept;

    // What the layers of a section need: their instances, which always have a
    // real voice, and how many of them need reader memory and a stream.
    struct MusicNeeds {
        std::uint32_t layers = 0;
        std::uint32_t decoders = 0;
        std::uint32_t streams = 0;
    };
    // Whether the pools have room for `needs`: now, or with `after_fades` when
    // the music that stops or waits is gone.
    [[nodiscard]] bool has_room_for_music(const MusicNeeds& needs, bool after_fades) const noexcept;
    // Lets the instances of the music group of `section`, which play() made,
    // start in one frame, when all of them are ready. The mixer finds that
    // frame, and stops the music before it. The step and the sample rate of
    // `section` come from its files. Only one group can wait for its start.
    void open_music(const SectionStart& section) noexcept { opening_ = section; }
    // Changes when the music group `group` starts, if it did not start yet.
    void set_music_start(std::uint32_t group, ChangeAt change_at) noexcept;
    // Changes how the music leaves the group `group`, which plays: its fade out,
    // and whether the music ends after its pass.
    void set_music_leave(std::uint32_t group, std::uint32_t fade_out_frames,
                         bool plays_once) noexcept;
    // Takes the music group `group` back when it did not start. When the mixer
    // starts it at this time, it plays: a later take_music_state() tells it.
    void cancel_music(std::uint32_t group) noexcept;
    // Takes the state of the music from the mixer: the instances of a section
    // that the music left, or that came to its end, count as stopping.
    void take_music_state(const MusicState& state) noexcept;
    // The place in the music of the instances of the music group `group`, or
    // null when none is live.
    [[nodiscard]] const MusicPlace* place_of_music(std::uint32_t group) const noexcept;
    // True while an instance of the music group `group` plays or waits for its
    // start, and does not fade out after a stop.
    [[nodiscard]] bool plays_music(std::uint32_t group) const noexcept;
    // Whether an instance plays the layer with the index `layer` for the music
    // with the number `group`.
    [[nodiscard]] bool plays_layer(std::uint32_t group, std::uint32_t layer) const noexcept;
    // True while the player hears an instance of the piece of music with the id
    // `piece`: one that plays or fades out, and whose voice did not end since
    // the last update.
    [[nodiscard]] bool hears_piece(std::uint32_t piece) const noexcept;
    // Stops the music group `group`, or all music for 0, with a fade of
    // `fade_frames`. A layer that fades out already keeps its fade when that
    // one ends first.
    void stop_music(std::uint32_t group, std::uint32_t fade_frames) noexcept;

    // Starts a new instance at the next update, after the stop of `plan`,
    // with the stream slot of `source`, and gives its handle.
    // The sound of `start` can be null: the instance then ends at the next
    // update.
    std::uint64_t play(const PlayPlan& plan, const InstanceStart& start,
                       const InstanceParams& params, const SourceTicket& source) noexcept;

    // The event of the instance of `handle`, or 0 for a file by its path. Gives Error::invalid_argument
    // for a handle that was never given and for a layer of the music, and
    // Error::stale_handle for an instance that ended.
    [[nodiscard]] std::expected<std::uint32_t, Error> event_of(std::uint64_t handle) noexcept;

    // Sets the parameter with the index `param` of the live instance of
    // `handle` (checked with event_of()) to `value`. Before the start
    // command, the value applies at once and `curves` gives the new curve
    // values; after it, the value moves at the next updates.
    void set_param(std::uint64_t handle, std::uint32_t param, double value,
                   const CurveSource& curves) noexcept;

    // Sets the place of the live instance of `handle` (checked with
    // event_of()). Before the start command, the place applies at once and
    // `spatial` gives its values; after it, at the next update_places().
    void set_place(std::uint64_t handle, const SourcePlace& place,
                   const SpatialSource& spatial) noexcept;

    // Gives new place values to the 3D instances whose place changed, or to
    // all of them when `listener_changed` is true, and plans a change
    // command for each instance whose values change.
    void update_places(bool listener_changed, const SpatialSource& spatial) noexcept;

    // Calls `change(instance)` for each live instance with a sound, which
    // can give its `start`, `params` and `curve` new values. Then plans a
    // change command when what its voice plays changed.
    template <class Change> void change_instances(const Change& change) noexcept {
        for (std::size_t index = 0; index < instances_.size(); ++index) {
            Instance& instance = instances_[index];
            if (!is_live(instance) || instance.start.voice.sound == nullptr) {
                continue;
            }
            const VoicePlan before = instance.start.voice;
            change(instance);
            finish_change(static_cast<std::uint32_t>(index), before);
        }
    }

    // The instances that are not free: they play, fade out after a stop, or
    // wait for their "ended" notification.
    [[nodiscard]] std::uint32_t live_count() const noexcept { return live_count_; }
    // The instances that have a real voice, also the ones whose voice fades
    // out to become virtual.
    [[nodiscard]] std::uint32_t voice_count() const noexcept;

    // The values of the instance with the index `index` for the debug tools.
    struct DebugValues {
        std::uint64_t handle = 0;
        InstanceState state = InstanceState::ended;
        // The volume that the voice choice uses (0 on a paused bus), for the
        // volumes `bus_gains` of the buses with their parents.
        float loudness = 0.0F;
    };
    [[nodiscard]] std::uint32_t size() const noexcept {
        return static_cast<std::uint32_t>(instances_.size());
    }
    [[nodiscard]] const Instance& at(std::uint32_t index) const noexcept {
        return instances_[index];
    }
    [[nodiscard]] DebugValues debug_values(std::uint32_t index,
                                           std::span<const float> bus_gains) const noexcept;

    // True when an instance uses the sound with `data`.
    [[nodiscard]] bool uses_sound(const SoundData& data) const noexcept;

    // Moves the parameter values of the instances to their targets over
    // `seconds`, and plans a change command for each instance whose curve
    // values change.
    void step_params(double seconds, const CurveSource& curves) noexcept;

    // Stops an instance at the next update, with a fade of `fade_frames`
    // frames, or with the fade out of its event when `event_fade` is true.
    // Gives the errors of event_of().
    [[nodiscard]] std::expected<void, Error> stop(std::uint64_t handle, std::uint32_t fade_frames,
                                                  bool event_fade) noexcept;
    // Ends the loop of an instance at the next update. Gives the errors of
    // stop().
    [[nodiscard]] std::expected<void, Error> end_loop(std::uint64_t handle) noexcept;
    // Pauses or resumes an instance at the next update. Gives the errors of
    // stop().
    [[nodiscard]] std::expected<void, Error> set_paused(std::uint64_t handle, bool paused) noexcept;
    // Stops the instances on the buses that are true in `buses`, by bus index,
    // as stop() does. An instance that fades out already keeps its fade when
    // that one ends first.
    void stop_buses(std::span<const bool> buses, std::uint32_t fade_frames,
                    bool event_fade) noexcept;

    // The state of the instance of `handle`. Gives Error::invalid_argument
    // for a handle that was never given.
    [[nodiscard]] std::expected<InstanceState, Error> state(std::uint64_t handle) const noexcept;

    // The play position of the live instance of `handle`, in seconds of its
    // sound. Before its start, it is the start position of the play. Gives
    // Error::invalid_argument for a handle that was never given, and
    // Error::stale_handle for an instance that ended.
    [[nodiscard]] std::expected<double, Error> play_position(std::uint64_t handle) noexcept;
    // The length of the sound file of the instance. Gives the errors of
    // play_position().
    [[nodiscard]] std::expected<FileLength, Error> length(std::uint64_t handle) noexcept;
    // The same for the instance with the index `index`.
    [[nodiscard]] double play_position_at(std::uint32_t index) const noexcept;

    // Moves the game time to `time` seconds. Ends the instances whose voices
    // finished, then, when `send` is true, chooses the instances with a real
    // voice for the volumes `bus_gains` of the buses (with their parents, for
    // each bus index), and sends the waiting starts, changes and stops in
    // call order. When the queue is full, the rest waits for the next
    // update. A stream that waits for its first blocks does not hold back
    // the instances after it.
    void update(double time, bool send, std::span<const float> bus_gains) noexcept;

    // Sets `playing` for each bus index: true when the real voice of an
    // instance plays on the bus. Instances that wait for their start, fade
    // out after a stop, are virtual or are paused do not count, and neither
    // does a stream on a bus with a volume of 0 in `bus_gains` (as in
    // update()): it keeps its voice there.
    void find_playing_buses(std::span<bool> playing,
                            std::span<const float> bus_gains) const noexcept;

    // Calls `notify(handle, event)` for each instance that ended since the
    // last call, except for the layers of the music, and frees its slot first.
    // `notify` can play and stop.
    template <class Notify> void notify_ended(const Notify& notify) noexcept {
        for (std::size_t index = 0; index < instances_.size(); ++index) {
            if (instances_[index].phase == InstancePhase::ended) {
                const auto slot = static_cast<std::uint32_t>(index);
                const std::uint64_t handle = handle_of(slot);
                const std::uint32_t event = instances_[index].start.rules.event;
                const bool music = is_music(instances_[index]);
                free_instance(slot);
                if (!music) {
                    notify(handle, event);
                }
            }
        }
    }

  private:
    // The instance of `handle`: Error::invalid_argument for a handle that
    // was never given, Error::stale_handle for an instance that ended.
    [[nodiscard]] std::expected<Instance*, Error> find(std::uint64_t handle) noexcept;
    // The same for an instance that the game can change: only the music
    // functions change the layers of the music, which must stay together.
    [[nodiscard]] std::expected<Instance*, Error> find_changeable(std::uint64_t handle) noexcept;
    // The slot of `handle`, or Error::invalid_argument for a handle that was
    // never given: generation 0, an index outside the pool, or a generation
    // of the slot that no play gave yet.
    [[nodiscard]] std::expected<std::uint32_t, Error>
    issued_slot(std::uint64_t handle) const noexcept;
    [[nodiscard]] std::uint64_t handle_of(std::uint32_t index) const noexcept;
    // The instance that the limit of `rules` stops, or no_index.
    [[nodiscard]] std::uint32_t limit_victim(const PlayRules& rules) const noexcept;
    // Ends the instances whose voice finished, and finds the voices that
    // became virtual.
    void read_voices() noexcept;
    // Chooses the instances that get a real voice: the streams, then the
    // first ones in the order of VoiceRank. Plans a change command for each
    // virtual instance that gets one.
    void choose_voices(std::span<const float> bus_gains) noexcept;
    // Puts the instances that can have a real voice in ranks_, the files with
    // a decoder first, and gives the counts of those and of all.
    struct RankCounts {
        std::size_t vorbis = 0;
        std::size_t all = 0;
    };
    [[nodiscard]] RankCounts rank_instances(std::span<const float> bus_gains) noexcept;
    // Sends the new pauses of the instances, makes the voices virtual that lost
    // the choice, and takes back the reader memory that they kept in a pause.
    // Gives false when the command queue is full.
    [[nodiscard]] bool send_losers() noexcept;
    // The step and the values that the voice of a started instance plays.
    [[nodiscard]] std::uint64_t step_of(const Instance& instance) const noexcept;
    [[nodiscard]] VoiceStart voice_values(const Instance& instance) const noexcept;
    // The volume of an instance as the game thread knows it: its gain and
    // its fade at the game time.
    [[nodiscard]] float loudness(const Instance& instance) const noexcept;
    // True when the game paused the instance, its bus or a parent of the bus.
    [[nodiscard]] bool is_paused(const Instance& instance) const noexcept;
    // The fade volume of an instance that the game thread expects: the one
    // of the mixer, or 0 for a stop with no fade that waits for the next
    // update.
    [[nodiscard]] float fade_volume(const Instance& instance) const noexcept;
    // The fade volume that the mixer plays at the game time: a stop that
    // waits for the next update does not change it yet.
    [[nodiscard]] float mixer_fade_volume(const Instance& instance) const noexcept;
    enum class PendingStep : std::uint8_t {
        // All changes of the instance went to the mixer, or it ended.
        done,
        // It waits for the first blocks of its stream, for reader memory or
        // for the resume of its bus.
        wait,
        // The command queue is full: the rest waits for the next update.
        queue_full,
    };

    // Sends the waiting start and stop of a pending instance, or ends an
    // instance that never started or whose sound cannot play.
    [[nodiscard]] PendingStep send_commands(std::uint32_t index) noexcept;
    // Sends the start of a pending instance, or ends one that never started
    // or whose sound cannot play.
    [[nodiscard]] PendingStep send_start(std::uint32_t index) noexcept;
    // Sends the pause of an instance when the mixer has another one. Gives
    // false when the command queue is full.
    [[nodiscard]] bool send_pause(std::uint32_t index) noexcept;
    // Sends the command that gives a virtual instance a real voice.
    [[nodiscard]] PendingStep send_make_real(std::uint32_t index) noexcept;
    // Takes reader memory for an instance that needs it and has none: free
    // memory, or the one that a paused instance keeps. Gives false when there
    // is none.
    [[nodiscard]] bool take_decoder(Instance& instance) noexcept;
    // Gives the reader memory of a paused instance back. Gives false when no
    // paused instance has any.
    [[nodiscard]] bool release_kept_decoder() noexcept;
    // True for an instance on a paused bus whose virtual voice keeps its
    // reader memory for the resume.
    [[nodiscard]] bool keeps_decoder(const Instance& instance) const noexcept;
    // True for an instance that waits for the resume of its bus and did not
    // start. A stream starts on a paused bus, so that its blocks are ready.
    [[nodiscard]] bool waits_for_resume(const Instance& instance) const noexcept;
    // Sends the voice values of an instance with a real voice. For a virtual
    // one, stores the step, and sends the values only when its bus changes.
    [[nodiscard]] PendingStep send_voice_values(std::uint32_t index) noexcept;
    // Sets the curve values of an instance; one that started sends them at
    // the next update.
    void set_curve(std::uint32_t index, const CurveValues& curve) noexcept;
    // Sets the place values of a 3D instance; one that started sends them
    // at the next update.
    void set_place_values(std::uint32_t index, const SpatialValues& values) noexcept;
    // Plans a change command for an instance whose voice plays other values
    // than those of `before`.
    void finish_change(std::uint32_t index, const VoicePlan& before) noexcept;
    // Marks a started instance to send its voice values at the next update.
    void send_values(std::uint32_t index) noexcept;
    // Marks an instance to stop with `fade_frames` at the next update.
    void request_stop(std::uint32_t index, std::uint32_t fade_frames) noexcept;
    // The same, but a fade out that ends first goes on.
    void stop_sooner(std::uint32_t index, std::uint32_t fade_frames) noexcept;
    // Sends what the music groups in the mixer need: false when the command
    // queue is full.
    [[nodiscard]] bool send_music_changes() noexcept;
    // Sends the start of the music group that opens, when the voices of all of
    // its instances are in the mixer.
    void send_music_start() noexcept;
    // Sends the changes of the instances in the pending list, up to a full
    // command queue.
    void send_pending() noexcept;
    // True while a voice of the music group that opens is not in the mixer yet,
    // or must still go.
    [[nodiscard]] bool waits_for_layers() const noexcept;
    // True for a layer of the music group that opens.
    [[nodiscard]] bool is_opening(const Instance& instance) const noexcept {
        return opening_.group != 0 && instance.start.music.group == opening_.group;
    }
    // A layer of the music group `group` that did not end, or null.
    [[nodiscard]] const Instance* find_layer(std::uint32_t group) const noexcept;
    // True for a layer of the music group that waits in the mixer for its start.
    [[nodiscard]] bool is_waiting(const Instance& instance) const noexcept {
        return waiting_.group != 0 && instance.start.music.group == waiting_.group;
    }
    // Notes the fade out of the stop command that went now, from the volume of
    // the mixer at this time.
    void note_stop_fade(Instance& instance) const noexcept;
    void add_pending(std::uint32_t index) noexcept;
    // Ends an instance whose voice the mixer does not play (any more). Its
    // notification waits.
    void end_instance(std::uint32_t index) noexcept;
    void free_instance(std::uint32_t index) noexcept;

    std::span<Instance> instances_;
    std::span<VoiceSlot> voices_;
    std::span<VoiceRank> ranks_;
    VoiceLimits limits_;
    // The live instances that always have a real voice: the streams and the
    // layers of the music. And the ones of them that need reader memory.
    std::uint32_t fixed_count_ = 0;
    std::uint32_t fixed_decoder_count_ = 0;
    // The music group whose files open, or group 0. Then the one that waits in
    // the mixer for its frame, and whether the mixer must get its start again,
    // one that the mixer must take back, and the last one that started.
    SectionStart opening_;
    SectionStart waiting_;
    bool waiting_changed_ = false;
    std::uint32_t cancelled_group_ = 0;
    // The new values of the group that plays, until the mixer has them.
    SectionStart changed_;
    std::uint32_t started_group_ = 0;
    // The instances that are not free.
    std::uint32_t live_count_ = 0;
    // The paused instances that keep reader memory, since the last choice.
    std::uint32_t kept_decoder_count_ = 0;
    CommandQueue* commands_;
    std::span<const bool> paused_buses_;
    SourcePool* sources_;
    std::uint32_t first_free_ = no_index;
    std::uint32_t first_pending_ = no_index;
    std::uint32_t last_pending_ = no_index;
    // The number of the last start command. 0 is never a start number, so
    // that the "finished" value of a voice that never played matches none.
    std::uint32_t start_count_ = 0;
    // The same for the make_virtual commands and the "left" values.
    std::uint32_t leave_count_ = 0;
    std::uint64_t play_count_ = 0;
    std::uint32_t output_rate_;
    double sample_rate_;
    // The game time in seconds: the sum of the times of all updates.
    double time_ = 0.0;
};

} // namespace rakit::audio
