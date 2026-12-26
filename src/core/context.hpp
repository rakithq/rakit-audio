#pragma once

#include "codec/vorbis.hpp"
#include "core/beat_clock.hpp"
#include "core/bus_meter.hpp"
#include "core/command_queue.hpp"
#include "core/debug_data.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/event_store.hpp"
#include "core/host_allocator.hpp"
#include "core/instance_pool.hpp"
#include "core/markers.hpp"
#include "core/mix.hpp"
#include "core/mixer.hpp"
#include "core/music_player.hpp"
#include "core/music_store.hpp"
#include "core/panner.hpp"
#include "core/parameters.hpp"
#include "core/plugins.hpp"
#include "core/random.hpp"
#include "core/source_pool.hpp"
#include "core/stream_calls.hpp"
#include "core/stream_ring.hpp"
#include "core/voice_source.hpp"
#include "data/mix_reader.hpp"
#include "data/sound_keys.hpp"
#include "rakit_audio.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio {

// The output format, the pool sizes and the host interfaces of a context,
// after the C API layer checked them.
struct ContextSettings {
    std::uint32_t sample_rate = 0;
    std::uint32_t channel_count = 0;
    std::uint32_t max_voices = 0;
    std::uint32_t max_instances = 0;
    std::uint32_t max_commands = 0;
    std::uint64_t random_seed = 0;
    rkau_file_interface files{};
    rkau_diagnostic_callback diagnostics{};
    rkau_notification_callback notifications{};
    rkau_stream_interface streams{};
    std::uint32_t max_streams = 0;
    std::uint32_t stream_block_size = 0;
    // The blocks of each stream ring: the blocks ahead plus the one that
    // plays.
    std::uint32_t stream_ring_blocks = 0;
    std::uint32_t max_decoders = 0;
    std::uint32_t decoder_memory_size = 0;
    std::uint32_t max_markers = 0;
    std::uint32_t max_stream_markers = 0;
    // In units of the game per second, more than 0.
    double speed_of_sound = static_cast<double>(RKAU_DEFAULT_SPEED_OF_SOUND);
    // The clock for the beat of the music, or one with no function.
    rkau_clock clock{};
};

// A play of a file by its path (rkau_file_play_desc), after the C API layer
// checked it.
struct FilePlay {
    std::string_view path;
    data::LoadMode mode = data::LoadMode::stream;
    // A bus id, or 0 for the master bus.
    std::uint32_t bus = 0;
    double volume_db = 0.0;
    bool loop = false;
    double fade_in_seconds = 0.0;
    double start_seconds = 0.0;
};

// The fixed-size memory of a context, from the host allocator.
struct ContextPools {
    std::span<Instance> instances;
    std::span<VoiceSlot> voices;
    std::span<VoiceRank> ranks;
    std::span<Command> commands;
    std::span<codec::VorbisMemoryUnit> decoders;
    std::span<codec::VorbisMemoryUnit> stream_decoders;
    std::span<std::uint32_t> free_decoders;
    std::span<StreamSlot> streams;
    std::span<StreamReader> readers;
    std::span<StreamBlock> blocks;
    std::span<std::byte> rings;
    // Empty when the context has no notification callback.
    std::span<MarkerReached> markers;
    // The marker memory of all streams; empty with no notification callback.
    std::span<std::byte> stream_markers;
};

// The use of one fixed-size pool of a context, for the debug tools.
struct PoolUse {
    std::uint32_t size = 0;
    std::uint32_t used = 0;
    std::uint32_t peak_used = 0;
    std::uint64_t bytes = 0;
};

// The fixed-size pools of a context, in the order of the RKAU_DEBUG_POOL_
// values.
enum class Pool : std::uint8_t {
    instances,
    voices,
    commands,
    decoders,
    streams,
    markers,
};
constexpr std::size_t pool_count = static_cast<std::size_t>(Pool::markers) + 1;

// All state of one context. The C API handle rkau_context points to it.
class Context {
  public:
    // Makes a context in memory from `allocator`.
    [[nodiscard]] static std::expected<Context*, Error>
    create(const HostAllocator& allocator, const ContextSettings& settings) noexcept;
    // Destroys a context from create() and releases all of its memory.
    static void destroy(Context* context) noexcept;

    Context(const HostAllocator& allocator, const ContextSettings& settings,
            const ContextPools& pools) noexcept;
    ~Context();
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
    Context(Context&&) = delete;
    Context& operator=(Context&&) = delete;

    // The memory source of the context.
    [[nodiscard]] const HostAllocator& allocator() const noexcept { return allocator_; }
    // True during load_event_file(), load_mix(), reload_file() and play_file(),
    // so also in their diagnostics callback.
    [[nodiscard]] bool is_loading() const noexcept { return loading_; }
    // True while the host has a stream read that it did not complete: the
    // context cannot be destroyed then.
    [[nodiscard]] bool has_pending_reads() const noexcept { return sources_.has_pending_reads(); }
    // The times that a stream had no data in time (Mixer::stream_underruns).
    [[nodiscard]] std::uint64_t stream_underruns() const noexcept {
        return mixer_.stream_underruns();
    }
    // The markers that the full marker queue dropped (Mixer::dropped_markers).
    [[nodiscard]] std::uint64_t dropped_markers() const noexcept {
        return mixer_.dropped_markers();
    }
    // The use of `pool` after the last change that the game thread made.
    [[nodiscard]] PoolUse pool_use(Pool pool) const noexcept {
        return std::span(pool_use_)[static_cast<std::size_t>(pool)];
    }
    // Game thread: uses `settings` for the debug data from the next update
    // (rkau_debug_enable).
    // The first call with RKAU_DEBUG_BUS_LEVELS makes the meter of the bus
    // levels: Error::out_of_memory when it cannot.
    [[nodiscard]] std::expected<void, Error> enable_debug(DebugSettings settings) noexcept;
    // The levels of the bus with `bus_id` in the last complete window, or
    // Error::invalid_argument for an id that the mix never gave.
    [[nodiscard]] std::expected<BusMeter::Levels, Error>
    bus_levels(std::uint32_t bus_id) const noexcept;
    // Game thread: turns the mono output on or off from the next update
    // (rkau_context_set_mono).
    void set_mono(bool mono) noexcept {
        // A game can set it again in each frame: the same value sends no
        // command.
        if (mono != next_mono_) {
            next_mono_ = mono;
            mono_changed_ = true;
        }
    }
    // Game thread: sets the time from the render call of a frame to the ear of
    // the player (rkau_context_set_output_delay).
    void set_output_delay(double seconds) noexcept { output_delay_seconds_ = seconds; }
    [[nodiscard]] std::uint32_t channel_count() const noexcept { return settings_.channel_count; }
    // The render times of the last render call and the last complete window.
    [[nodiscard]] RenderTimes render_times() const noexcept { return mixer_.timer().times(); }

    // A live instance and its voice, for the debug tools.
    struct DebugVoice {
        std::uint64_t handle = 0;
        InstanceState state = InstanceState::ended;
        // The event and its name. For a layer of the music, 0 and the name of
        // the piece. For a file by its path, 0 and the path.
        std::uint32_t event = 0;
        std::string_view event_name;
        // The bus id, and its name.
        std::uint32_t bus = 0;
        std::string_view bus_name;
        std::uint8_t priority = 0;
        bool spatial = false;
        // The volume that the voice choice uses: 0 on a paused bus.
        float loudness = 0.0F;
        // The play position in seconds of the sound, which the audio thread
        // gave last.
        double play_seconds = 0.0;
        Vector3 position;
    };

    // Calls `visit(voice)` with a DebugVoice for each live instance, in the
    // order of the instance slots, and gives the number of them.
    template <class Visit>
    [[nodiscard]] std::uint32_t visit_debug_voices(const Visit& visit) const noexcept {
        std::array<float, data::max_buses> gains_memory{};
        const std::span<float> gains = std::span(gains_memory).first(mix_.bus_count());
        mix_.compute_bus_gains(gains);
        std::uint32_t count = 0;
        for (std::uint32_t index = 0; index < instances_.size(); ++index) {
            const Instance& instance = instances_.at(index);
            if (!is_live(instance)) {
                continue;
            }
            visit(debug_voice(index, gains));
            ++count;
        }
        return count;
    }
    [[nodiscard]] std::uint32_t sample_rate() const noexcept { return settings_.sample_rate; }
    // True during update(), so also in its notification callback.
    [[nodiscard]] bool is_updating() const noexcept { return updating_; }

    // Game thread: adds an effect plug-in (rkau_effect_register).
    [[nodiscard]] std::expected<void, Error> register_effect(const rkau_effect_desc& desc) noexcept;
    // Game thread: adds a decoder plug-in (rkau_decoder_register).
    [[nodiscard]] std::expected<void, Error>
    register_decoder(const rkau_decoder_desc& desc) noexcept;
    // Game thread: loads an event file and its sound files.
    [[nodiscard]] std::expected<void, Error> load_event_file(std::string_view path) noexcept;
    [[nodiscard]] std::expected<std::uint32_t, Error>
    find_event(std::string_view name) const noexcept {
        return events_.find(name);
    }
    // The id of the piece of music with `name`, and of a section of it
    // (rkau_music_find, rkau_music_find_section).
    [[nodiscard]] std::expected<std::uint32_t, Error>
    find_music(std::string_view name) const noexcept {
        return events_.music().find(name);
    }
    [[nodiscard]] std::expected<std::uint32_t, Error>
    find_music_section(std::uint32_t music, std::string_view name) const noexcept {
        return events_.music().find_section(music, name);
    }
    // Game thread: plays a section of a piece of music, and stops the music
    // (rkau_music_play, rkau_music_stop).
    [[nodiscard]] std::expected<void, Error> play_music(std::uint32_t music,
                                                        std::uint32_t section) noexcept;
    [[nodiscard]] std::expected<void, Error> stop_music(float fade_seconds) noexcept;
    // Game thread: the beat that the player hears at `time` of the clock of the
    // host (rkau_music_get_beat). Error::invalid_argument with no clock.
    [[nodiscard]] std::expected<HeardBeat, Error> heard_beat(std::uint64_t time) const noexcept;
    // Game thread: sets a parameter of a piece of music (rkau_music_set_param).
    [[nodiscard]] std::expected<void, Error>
    set_music_param(std::uint32_t music, std::uint32_t param, double value) noexcept;
    // Game thread: plays an event from `start_seconds` of its sound
    // (rkau_event_play_at).
    [[nodiscard]] std::expected<std::uint64_t, Error> play_event(std::uint32_t event,
                                                                 double start_seconds) noexcept;
    // Game thread: plays a file by its path (rkau_file_play).
    [[nodiscard]] std::expected<std::uint64_t, Error> play_file(const FilePlay& play) noexcept;
    // Game thread: the length of the sound of an instance
    // (rkau_instance_get_length).
    [[nodiscard]] std::expected<FileLength, Error>
    instance_length(std::uint64_t instance) noexcept {
        return instances_.length(instance);
    }
    [[nodiscard]] std::expected<double, Error>
    instance_play_position(std::uint64_t instance) noexcept {
        return instances_.play_position(instance);
    }
    // The id of the parameter with `name`: its index plus 1.
    [[nodiscard]] std::expected<std::uint32_t, Error>
    find_param(std::string_view name) const noexcept;
    // Game thread: sets the start value of a parameter of an event, or the
    // value of a parameter of an instance (rkau_event_set_param,
    // rkau_instance_set_param).
    [[nodiscard]] std::expected<void, Error>
    set_event_param(std::uint32_t event, std::uint32_t param, double value) noexcept;
    [[nodiscard]] std::expected<void, Error>
    set_instance_param(std::uint64_t instance, std::uint32_t param, double value) noexcept;
    // The number of the value `name` of the parameter with the id `param`.
    [[nodiscard]] std::expected<std::uint32_t, Error>
    find_param_value(std::uint32_t param, std::string_view name) const noexcept;
    // Game thread: loads the mix file, and finds the bus of each event.
    [[nodiscard]] std::expected<void, Error> load_mix(std::string_view path) noexcept;
    // Game thread: loads the files of the context at `path` again
    // (rkau_file_changed).
    [[nodiscard]] std::expected<void, Error> reload_file(std::string_view path) noexcept;
    [[nodiscard]] std::expected<std::uint32_t, Error>
    find_bus(std::string_view name) const noexcept {
        return mix_.find(name);
    }
    [[nodiscard]] std::expected<void, Error> set_bus_paused(std::uint32_t bus,
                                                            bool paused) noexcept {
        return mix_.set_paused(bus, paused);
    }
    [[nodiscard]] std::expected<void, Error> set_bus_volume(std::uint32_t bus,
                                                            float volume) noexcept {
        return mix_.set_player_volume(bus, volume);
    }
    [[nodiscard]] std::expected<float, Error> bus_volume(std::uint32_t bus) const noexcept {
        return mix_.player_volume_of_id(bus);
    }
    [[nodiscard]] std::expected<std::uint32_t, Error>
    find_snapshot(std::string_view name) const noexcept {
        return mix_.find_snapshot(name);
    }
    [[nodiscard]] std::expected<void, Error> set_snapshot_active(std::uint32_t snapshot,
                                                                 bool active) noexcept {
        return mix_.set_snapshot_active(snapshot, active);
    }
    [[nodiscard]] std::expected<void, Error> stop_instance(std::uint64_t instance,
                                                           float fade_seconds) noexcept;
    // Game thread: ends the loop of an instance (rkau_instance_end_loop).
    [[nodiscard]] std::expected<void, Error> end_instance_loop(std::uint64_t instance) noexcept;
    // Game thread: pauses or resumes an instance (rkau_instance_set_paused).
    [[nodiscard]] std::expected<void, Error> set_instance_paused(std::uint64_t instance,
                                                                 bool paused) noexcept;
    // Game thread: stops the instances on a bus and the buses below it
    // (rkau_bus_stop_all).
    [[nodiscard]] std::expected<void, Error> stop_bus(std::uint32_t bus,
                                                      float fade_seconds) noexcept;
    // Game thread: sets the listener for the next update
    // (rkau_listener_set).
    [[nodiscard]] std::expected<void, Error> set_listener(const Listener& listener) noexcept;
    // Game thread: sets the place of an instance
    // (rkau_instance_set_position).
    [[nodiscard]] std::expected<void, Error> set_instance_place(std::uint64_t instance,
                                                                const SourcePlace& place) noexcept;
    // True during update() and destroy(), which call the host callbacks
    // (notifications, streams), and during a stream callback: these cannot
    // update or destroy the context then.
    [[nodiscard]] bool is_busy() const noexcept {
        return updating_ || destroying_ || in_host_call();
    }
    [[nodiscard]] std::expected<InstanceState, Error>
    instance_state(std::uint64_t instance) const noexcept {
        return instances_.state(instance);
    }
    // Game thread: moves the game logic forward by `delta_seconds` and
    // gives the notifications. Gives Error::invalid_argument when a
    // notification callback calls it.
    [[nodiscard]] std::expected<void, Error> update(double delta_seconds) noexcept;

    // Fills `out_frames` with the next `frame_count` frames of the output:
    // interleaved samples, one for each output channel, for each frame. It
    // never allocates and never waits, because the audio thread calls it.
    void render(float* out_frames, std::uint32_t frame_count) noexcept;

  private:
    static void report(void* user_data, const Diagnostic& diagnostic) noexcept;
    // Gives a warning about a plug-in, with no file.
    static void report_plugin(void* user_data, std::string_view message) noexcept;
    // Gives a warning about the sound file of a stream (StreamWarning).
    static void report_stream(void* user_data, std::string_view path,
                              std::string_view message) noexcept;
    // A parameter of an event or a piece of music and a value for it, after the checks of
    // checked_param().
    struct ParamValue {
        // The index of the parameter in the parameters of its owner.
        std::uint32_t index = 0;
        // A number, or the index of a value in the values of the parameter.
        double value = 0.0;
    };
    // Checks that `params`, the parameters of an event or a piece of music, have
    // the one with the id `param`, and that `value` is in its range or is one of
    // its value numbers.
    [[nodiscard]] std::expected<ParamValue, Error> checked_param(std::span<const EventParam> params,
                                                                 std::uint32_t param,
                                                                 double value) const noexcept;
    // The curve values of the event with the id `event` for `params`.
    [[nodiscard]] CurveValues evaluate_curves(std::uint32_t event,
                                              const InstanceParams& params) noexcept;
    static CurveValues evaluate_for(void* user_data, std::uint32_t event,
                                    const InstanceParams& params) noexcept;
    [[nodiscard]] CurveSource curve_source() noexcept {
        return CurveSource{.user_data = this, .evaluate = &Context::evaluate_for};
    }
    // The place values of an instance of the event with the id `event` at
    // `place`.
    [[nodiscard]] SpatialValues evaluate_place(std::uint32_t event,
                                               const SourcePlace& place) noexcept;
    static SpatialValues evaluate_place_for(void* user_data, std::uint32_t event,
                                            const SourcePlace& place) noexcept;
    [[nodiscard]] SpatialSource spatial_source() noexcept {
        return SpatialSource{.user_data = this, .evaluate = &Context::evaluate_place_for};
    }
    // The fade of a stop from the C API: its frames, or the fade out of the
    // event.
    struct StopRequest {
        std::uint32_t fade_frames = 0;
        bool event_fade = false;
    };
    // Checks a stop and its fade time. Gives Error::invalid_argument for a
    // fade that is not valid, and from a host call.
    [[nodiscard]] std::expected<StopRequest, Error>
    find_stop_fade(float fade_seconds) const noexcept;
    // Gives a marker notification for each marker in the marker queue.
    void notify_markers() noexcept;
    // Sets the sizes and the bytes of the pools.
    void measure_pools() noexcept;
    // Sets the use of `pool` to `used`, and its peak.
    void use_pool(Pool pool, std::uint32_t used) noexcept;
    // Sets the use of the pools of instances, voices, commands, decoders and
    // streams after a change.
    void track_pools() noexcept;
    // True when a load cannot start now.
    [[nodiscard]] bool cannot_load() const noexcept {
        return loading_ || updating_ || destroying_ || in_host_call();
    }
    // True while a stream callback or a plug-in call runs: in the middle of a
    // change of the instances, the mix or the sounds.
    [[nodiscard]] bool in_host_call() const noexcept {
        return streams_.in_call() || plugins_.in_call();
    }
    // Loads the event file with the index `file` again, and gives the
    // instances of its events the new values.
    [[nodiscard]] std::expected<void, Error> reload_event_file(std::uint32_t file) noexcept;
    // The piece of the music layer `instance` when it has the bus name that it
    // had at the start of the layer, else nullptr.
    [[nodiscard]] const Piece* piece_with_bus(const Instance& instance) const noexcept;
    // Finds the buses of the events that the event file with the index `file`
    // gave now, and gives their instances the new values.
    void use_events(std::uint32_t file) noexcept;
    // Loads the mix file again, and moves the events and the instances to
    // their buses in it.
    [[nodiscard]] std::expected<void, Error> reload_mix() noexcept;
    // True for an instance of an event, and false for a layer of the music and
    // for a file by its path.
    [[nodiscard]] static bool has_event(const Instance& instance) noexcept {
        return instance.start.rules.event != 0;
    }
    // Gives `instance` the new values of `event`, its event.
    void take_values(Instance& instance, const Event& event) noexcept;
    // Sets the bus of each event and each piece of music of the event file with
    // the index `file`, or of all for EventStore::no_file, from its bus name.
    // One whose bus is not in the mix plays on the master bus.
    void find_buses(std::uint32_t file) noexcept;
    // With a mix, warns about each event and each piece of music of `file` (or
    // of all files) whose bus is not in the mix. Call it after the instances took their new
    // buses: a callback can read them.
    void warn_missing_buses(std::uint32_t file) noexcept;
    // `seconds` (0 or more) as frames of the output, rounded, at most the
    // largest count.
    [[nodiscard]] std::uint32_t seconds_to_frames(double seconds) const noexcept;

    HostAllocator allocator_;
    ContextSettings settings_;
    ContextPools pools_;
    // Before the mix and the events, whose effects and sounds use it.
    PluginRegistry plugins_;
    CommandQueue commands_;
    MarkerQueue markers_;
    Mix mix_;
    // For each bus index, whether a sound plays on it: work memory of the
    // ducking in update().
    std::array<bool, data::max_buses> playing_buses_{};
    // True when the next update sends the bus values before the instances.
    bool values_wait_ = false;
    Mixer mixer_;
    StreamCalls streams_;
    SourcePool sources_;
    InstancePool instances_;
    MusicPlayer music_;
    double output_delay_seconds_ = 0.0;
    EventStore events_;
    Random random_;
    // The path of the file that the diagnostics are about, during a load.
    std::string_view diagnostics_file_;
    bool loading_ = false;
    bool updating_ = false;
    bool destroying_ = false;
    // The game time in seconds: the sum of the times of all updates.
    double game_time_ = 0.0;
    // The listener that the 3D instances use, and the one of the last
    // set_listener(), which the next update applies.
    Listener listener_;
    Listener next_listener_;
    bool listener_changed_ = false;
    std::array<PoolUse, pool_count> pool_use_{};
    // The DebugVoice of the live instance with the index `index`.
    [[nodiscard]] DebugVoice debug_voice(std::uint32_t index,
                                         std::span<const float> bus_gains) const noexcept;
    // Debug settings that wait for the next update.
    DebugSettings next_debug_;
    // The meter of the bus levels, from the first enable_debug() that turns
    // them on.
    BusMeter* meter_ = nullptr;
    bool debug_changed_ = false;
    // The last mono setting, and whether it waits for the next update.
    bool next_mono_ = false;
    bool mono_changed_ = false;
};

} // namespace rakit::audio
