#include "core/context.hpp"
#include "core/beat_clock.hpp"

#include "codec/vorbis.hpp"
#include "codec/vorbis_file.hpp"
#include "codec/wav_markers.hpp"
#include "core/bus_graph.hpp"
#include "core/bus_meter.hpp"
#include "core/command_queue.hpp"
#include "core/curves.hpp"
#include "core/debug_data.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/event_settings.hpp"
#include "core/event_store.hpp"
#include "core/host_allocator.hpp"
#include "core/instance_pool.hpp"
#include "core/loop_points.hpp"
#include "core/markers.hpp"
#include "core/mix.hpp"
#include "core/mix_loops.hpp"
#include "core/mix_names.hpp"
#include "core/mixer.hpp"
#include "core/mono_mix.hpp"
#include "core/music_player.hpp"
#include "core/music_store.hpp"
#include "core/name_index.hpp"
#include "core/panner.hpp"
#include "core/param_values.hpp"
#include "core/parameters.hpp"
#include "core/play_values.hpp"
#include "core/source_pool.hpp"
#include "core/stream_ring.hpp"
#include "core/voice_source.hpp"
#include "data/mix_reader.hpp"
#include "data/sound_keys.hpp"
#include "rakit_audio.h"
#include "rakit_audio_debug.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <span>
#include <string_view>

namespace rakit::audio {
namespace {

// The bytes of the decoder slot of a stream: decoder_memory_size, rounded up
// to whole memory units.
std::size_t decoder_slot_size(const ContextSettings& settings) noexcept {
    return codec::vorbis_memory_units(settings.decoder_memory_size) *
           sizeof(codec::VorbisMemoryUnit);
}

// The bytes of the decoder memory of one stream, with its decoder states.
std::size_t stream_decoder_size(const ContextSettings& settings) noexcept {
    return decoder_slot_size(settings) + stream_state_memory_size();
}

// The bytes of the reader slot of a Vorbis or MP3 file in memory, in whole
// memory units.
std::size_t reader_slot_size(const ContextSettings& settings) noexcept {
    return codec::vorbis_memory_units(codec::vorbis_reader_slot_size(decoder_slot_size(settings))) *
           sizeof(codec::VorbisMemoryUnit);
}

// The pools of a context, made one by one. On failure, the destructor
// releases the ones that it has.
class PoolMaker {
  public:
    explicit PoolMaker(const HostAllocator& allocator) noexcept : allocator_(allocator) {}
    ~PoolMaker() {
        if (!kept_) {
            release(allocator_, pools_);
        }
    }
    PoolMaker(const PoolMaker&) = delete;
    PoolMaker& operator=(const PoolMaker&) = delete;
    PoolMaker(PoolMaker&&) = delete;
    PoolMaker& operator=(PoolMaker&&) = delete;

    std::expected<void, Error> make(const ContextSettings& settings) noexcept {
        const std::expected<Instance*, Error> instances =
            allocator_.create_array<Instance>(settings.max_instances, RKAU_MEMORY_TAG_POOL);
        if (!instances) {
            return std::unexpected(instances.error());
        }
        pools_.instances = std::span(*instances, settings.max_instances);
        const std::expected<VoiceSlot*, Error> voices =
            allocator_.create_array<VoiceSlot>(settings.max_instances, RKAU_MEMORY_TAG_POOL);
        if (!voices) {
            return std::unexpected(voices.error());
        }
        pools_.voices = std::span(*voices, settings.max_instances);
        const std::expected<VoiceRank*, Error> ranks =
            allocator_.create_array<VoiceRank>(settings.max_instances, RKAU_MEMORY_TAG_POOL);
        if (!ranks) {
            return std::unexpected(ranks.error());
        }
        pools_.ranks = std::span(*ranks, settings.max_instances);
        // The queue needs a power of two (CommandQueue).
        const std::uint32_t command_count = std::bit_ceil(settings.max_commands);
        const std::expected<Command*, Error> commands =
            allocator_.create_array<Command>(command_count, RKAU_MEMORY_TAG_POOL);
        if (!commands) {
            return std::unexpected(commands.error());
        }
        pools_.commands = std::span(*commands, command_count);
        if (settings.notifications.notify != nullptr) {
            // The queue needs a power of two (MarkerQueue).
            const std::uint32_t marker_count = std::bit_ceil(settings.max_markers);
            const std::expected<MarkerReached*, Error> markers =
                allocator_.allocate_array<MarkerReached>(marker_count, RKAU_MEMORY_TAG_POOL);
            if (!markers) {
                return std::unexpected(markers.error());
            }
            pools_.markers = std::span(*markers, marker_count);
        }
        return make_sources(settings);
    }

    // The decoder and stream memory.
    std::expected<void, Error> make_sources(const ContextSettings& settings) noexcept {
        if (const std::expected<void, Error> decoders =
                make_decoders(reader_slot_size(settings), settings.max_decoders, pools_.decoders);
            !decoders) {
            return decoders;
        }
        if (const std::expected<void, Error> decoders = make_decoders(
                stream_decoder_size(settings), settings.max_streams, pools_.stream_decoders);
            !decoders) {
            return decoders;
        }
        const std::expected<std::uint32_t*, Error> free_decoders =
            allocator_.allocate_array<std::uint32_t>(settings.max_decoders, RKAU_MEMORY_TAG_POOL);
        if (!free_decoders) {
            return std::unexpected(free_decoders.error());
        }
        pools_.free_decoders = std::span(*free_decoders, settings.max_decoders);
        const std::expected<StreamSlot*, Error> streams =
            allocator_.create_array<StreamSlot>(settings.max_streams, RKAU_MEMORY_TAG_POOL);
        if (!streams) {
            return std::unexpected(streams.error());
        }
        pools_.streams = std::span(*streams, settings.max_streams);
        const std::expected<StreamReader*, Error> readers =
            allocator_.create_array<StreamReader>(settings.max_streams, RKAU_MEMORY_TAG_POOL);
        if (!readers) {
            return std::unexpected(readers.error());
        }
        pools_.readers = std::span(*readers, settings.max_streams);
        const std::size_t block_count =
            std::size_t{settings.max_streams} * settings.stream_ring_blocks;
        const std::expected<StreamBlock*, Error> blocks =
            allocator_.create_array<StreamBlock>(block_count, RKAU_MEMORY_TAG_STREAM);
        if (!blocks) {
            return std::unexpected(blocks.error());
        }
        pools_.blocks = std::span(*blocks, block_count);
        // Each ring has one more block for the mirror.
        const std::size_t ring_size =
            (std::size_t{settings.stream_ring_blocks} + 1) * settings.stream_block_size;
        if (ring_size / settings.stream_block_size !=
                settings.stream_ring_blocks + std::size_t{1} ||
            ring_size > std::numeric_limits<std::size_t>::max() / settings.max_streams) {
            return std::unexpected(Error::out_of_memory);
        }
        const std::expected<std::byte*, Error> rings = allocator_.allocate_array<std::byte>(
            ring_size * settings.max_streams, RKAU_MEMORY_TAG_STREAM);
        if (!rings) {
            return std::unexpected(rings.error());
        }
        pools_.rings = std::span(*rings, ring_size * settings.max_streams);
        // The marker memory of the streams, only for a context that gives
        // marker notifications.
        const std::size_t marker_size =
            settings.notifications.notify != nullptr
                ? stream_marker_memory_size(settings.stream_block_size, settings.max_stream_markers)
                : 0;
        if (marker_size > 0) {
            if (marker_size > std::numeric_limits<std::size_t>::max() / settings.max_streams) {
                return std::unexpected(Error::out_of_memory);
            }
            const std::expected<std::byte*, Error> markers = allocator_.allocate_array<std::byte>(
                marker_size * settings.max_streams, RKAU_MEMORY_TAG_STREAM);
            if (!markers) {
                return std::unexpected(markers.error());
            }
            pools_.stream_markers = std::span(*markers, marker_size * settings.max_streams);
        }
        for (std::size_t index = 0; index < pools_.streams.size(); ++index) {
            StreamSlot& slot = pools_.streams[index];
            slot.ring = pools_.rings.subspan(index * ring_size, ring_size);
            slot.blocks = pools_.blocks.subspan(index * settings.stream_ring_blocks,
                                                settings.stream_ring_blocks);
            slot.block_size = settings.stream_block_size;
            if (marker_size > 0) {
                slot.marker_memory =
                    pools_.stream_markers.subspan(index * marker_size, marker_size);
            }
        }
        return {};
    }

    // Work memory for `count` decoders of `size` bytes, a multiple of the
    // memory unit.
    std::expected<void, Error> make_decoders(std::size_t size, std::uint32_t count,
                                             std::span<codec::VorbisMemoryUnit>& out) noexcept {
        const std::size_t units = size / sizeof(codec::VorbisMemoryUnit);
        if (units > std::numeric_limits<std::size_t>::max() / count) {
            return std::unexpected(Error::out_of_memory);
        }
        const std::expected<codec::VorbisMemoryUnit*, Error> memory =
            allocator_.allocate_array<codec::VorbisMemoryUnit>(units * count, RKAU_MEMORY_TAG_POOL);
        if (!memory) {
            return std::unexpected(memory.error());
        }
        out = std::span(*memory, units * count);
        return {};
    }

    // Gives the pools to the caller, who releases them.
    ContextPools keep() noexcept {
        kept_ = true;
        return pools_;
    }

    static void release(const HostAllocator& allocator, const ContextPools& pools) noexcept {
        if (pools.instances.data() != nullptr) {
            allocator.deallocate_array(pools.instances.data(), pools.instances.size(),
                                       RKAU_MEMORY_TAG_POOL);
        }
        if (pools.voices.data() != nullptr) {
            allocator.deallocate_array(pools.voices.data(), pools.voices.size(),
                                       RKAU_MEMORY_TAG_POOL);
        }
        if (pools.ranks.data() != nullptr) {
            allocator.deallocate_array(pools.ranks.data(), pools.ranks.size(),
                                       RKAU_MEMORY_TAG_POOL);
        }
        if (pools.commands.data() != nullptr) {
            allocator.deallocate_array(pools.commands.data(), pools.commands.size(),
                                       RKAU_MEMORY_TAG_POOL);
        }
        if (pools.markers.data() != nullptr) {
            allocator.deallocate_array(pools.markers.data(), pools.markers.size(),
                                       RKAU_MEMORY_TAG_POOL);
        }
        release_sources(allocator, pools);
    }

    static void release_sources(const HostAllocator& allocator,
                                const ContextPools& pools) noexcept {
        if (pools.decoders.data() != nullptr) {
            allocator.deallocate_array(pools.decoders.data(), pools.decoders.size(),
                                       RKAU_MEMORY_TAG_POOL);
        }
        if (pools.stream_decoders.data() != nullptr) {
            allocator.deallocate_array(pools.stream_decoders.data(), pools.stream_decoders.size(),
                                       RKAU_MEMORY_TAG_POOL);
        }
        if (pools.free_decoders.data() != nullptr) {
            allocator.deallocate_array(pools.free_decoders.data(), pools.free_decoders.size(),
                                       RKAU_MEMORY_TAG_POOL);
        }
        if (pools.streams.data() != nullptr) {
            allocator.deallocate_array(pools.streams.data(), pools.streams.size(),
                                       RKAU_MEMORY_TAG_POOL);
        }
        if (pools.readers.data() != nullptr) {
            allocator.deallocate_array(pools.readers.data(), pools.readers.size(),
                                       RKAU_MEMORY_TAG_POOL);
        }
        if (pools.blocks.data() != nullptr) {
            allocator.deallocate_array(pools.blocks.data(), pools.blocks.size(),
                                       RKAU_MEMORY_TAG_STREAM);
        }
        if (pools.stream_markers.data() != nullptr) {
            allocator.deallocate_array(pools.stream_markers.data(), pools.stream_markers.size(),
                                       RKAU_MEMORY_TAG_STREAM);
        }
        if (pools.rings.data() != nullptr) {
            allocator.deallocate_array(pools.rings.data(), pools.rings.size(),
                                       RKAU_MEMORY_TAG_STREAM);
        }
    }

  private:
    HostAllocator allocator_;
    ContextPools pools_;
    bool kept_ = false;
};

} // namespace

std::expected<Context*, Error> Context::create(const HostAllocator& allocator,
                                               const ContextSettings& settings) noexcept {
    PoolMaker maker(allocator);
    if (const std::expected<void, Error> made = maker.make(settings); !made) {
        return std::unexpected(made.error());
    }
    const std::expected<Context*, Error> context =
        allocator.create<Context>(RKAU_MEMORY_TAG_CONTEXT, allocator, settings, maker.keep());
    if (!context) {
        // The context did not take the pools.
        PoolMaker::release(allocator, maker.keep());
    }
    return context;
}

void Context::destroy(Context* context) noexcept {
    // The destructor closes the open streams through the host.
    context->destroying_ = true;
    context->allocator_.destroy(context, RKAU_MEMORY_TAG_CONTEXT);
}

Context::Context(const HostAllocator& allocator, const ContextSettings& settings,
                 const ContextPools& pools) noexcept
    : allocator_(allocator), settings_(settings), pools_(pools), plugins_(allocator),
      commands_(pools.commands), markers_(pools.markers),
      mix_(allocator, settings.sample_rate, settings.channel_count, plugins_),
      mixer_(best_mix_loops(), pools.voices, commands_, pools.markers.empty() ? nullptr : &markers_,
             settings.channel_count, settings.sample_rate, mix_.ramp_frames(),
             ramp_frames_of(mono_ramp_seconds, settings.sample_rate), settings.clock),
      streams_(settings.streams),
      sources_(
          SourceMemory{
              .decoders = std::as_writable_bytes(pools.decoders),
              .decoder_stride = reader_slot_size(settings),
              .stream_decoders = std::as_writable_bytes(pools.stream_decoders),
              .stream_decoder_stride = stream_decoder_size(settings),
              .free_decoders = pools.free_decoders,
              .streams = pools.streams,
              .readers = pools.readers,
          },
          streams_, settings.max_stream_markers, plugins_),
      instances_(pools.instances, pools.voices, pools.ranks,
                 VoiceLimits{.voices = settings.max_voices, .decoders = settings.max_decoders},
                 commands_, sources_, mix_.paused_buses(), settings.sample_rate),
      music_(instances_, sources_, settings.sample_rate),
      events_(allocator,
              SoundSettings{
                  .files = settings.files,
                  .streams = &streams_,
                  .decoder_memory_size = decoder_slot_size(settings),
                  .plugins = &plugins_,
                  .plugin_slot_size = reader_slot_size(settings),
                  .stream_ring_size =
                      std::size_t{settings.stream_ring_blocks} * settings.stream_block_size,
                  .max_streams = settings.max_streams,
              }),
      random_(settings.random_seed) {
    measure_pools();
}

Context::~Context() {
    // The host gets each stream back. The C API layer checked that no read
    // is pending.
    sources_.close_all();
    if (meter_ != nullptr) {
        allocator_.destroy(meter_, RKAU_MEMORY_TAG_CONTEXT);
    }
    PoolMaker::release(allocator_, pools_);
}

std::expected<void, Error> Context::register_effect(const rkau_effect_desc& desc) noexcept {
    if (cannot_load()) {
        return std::unexpected(Error::invalid_argument);
    }
    return plugins_.add_effect(desc);
}

std::expected<void, Error> Context::register_decoder(const rkau_decoder_desc& desc) noexcept {
    if (cannot_load()) {
        return std::unexpected(Error::invalid_argument);
    }
    return plugins_.add_decoder(desc);
}

std::expected<void, Error> Context::load_event_file(std::string_view path) noexcept {
    // A load from inside the diagnostics callback of a load would change the
    // lists that the outer load reserved room in. A load from inside a
    // notification callback would read sound files in the middle of the
    // update, and one from a stream callback in the middle of a change of
    // the instances and their streams, also during a destroy.
    if (cannot_load()) {
        return std::unexpected(Error::invalid_argument);
    }
    loading_ = true;
    diagnostics_file_ = path;
    const std::uint32_t file = events_.file_count();
    const std::expected<void, Error> loaded =
        events_.load(path, DiagnosticSink(&Context::report, this));
    if (loaded) {
        // The file can bring a removed event back that still has instances.
        use_events(file);
    }
    diagnostics_file_ = {};
    loading_ = false;
    return loaded;
}

std::expected<void, Error> Context::load_mix(std::string_view path) noexcept {
    // The same rules as for an event file load: a mix load also changes the
    // bus of each event, and the next update sends the new buses before the
    // starts.
    if (cannot_load()) {
        return std::unexpected(Error::invalid_argument);
    }
    loading_ = true;
    diagnostics_file_ = path;
    const std::expected<void, Error> loaded =
        mix_.load(path, settings_.files, DiagnosticSink(&Context::report, this));
    if (loaded) {
        find_buses(EventStore::no_file);
        warn_missing_buses(EventStore::no_file);
    }
    diagnostics_file_ = {};
    loading_ = false;
    return loaded;
}

std::expected<void, Error> Context::reload_file(std::string_view path) noexcept {
    if (cannot_load()) {
        return std::unexpected(Error::invalid_argument);
    }
    loading_ = true;
    // One path can be more than one file of the context, such as an event
    // file that the host gives as the mix too. The first error counts.
    std::expected<void, Error> result;
    const auto check = [&result](const std::expected<void, Error>& reloaded) noexcept {
        if (result) {
            result = reloaded;
        }
    };
    if (mix_.is_file(path)) {
        check(reload_mix());
    }
    if (const std::uint32_t file = events_.find_file(path); file != EventStore::no_file) {
        check(reload_event_file(file));
    }
    diagnostics_file_ = path;
    check(events_.reload_sound(path, DiagnosticSink(&Context::report, this)));
    // A sound file that could not load joins its events now.
    for (std::uint32_t file = 0; file < events_.file_count(); ++file) {
        if (events_.misses_sound(file, path)) {
            check(reload_event_file(file));
        }
    }
    diagnostics_file_ = {};
    loading_ = false;
    return result;
}

std::expected<void, Error> Context::reload_mix() noexcept {
    diagnostics_file_ = mix_.path();
    const std::expected<void, Error> reloaded =
        mix_.reload(settings_.files, DiagnosticSink(&Context::report, this));
    if (!reloaded) {
        return reloaded;
    }
    find_buses(EventStore::no_file);
    instances_.change_instances([this](Instance& instance) noexcept {
        VoicePlan& plan = instance.start.voice;
        instance.sent_bus = Instance::unknown_bus;
        if (!has_event(instance)) {
            const Piece* const piece = is_music(instance) ? piece_with_bus(instance) : nullptr;
            plan.bus = piece != nullptr ? piece->bus : mix_.moved_bus(plan.bus);
            return;
        }
        const Event& event = events_.found_event(instance.start.rules.event);
        plan.bus = event.removed ? mix_.moved_bus(plan.bus) : event.bus;
    });
    // After the change of the instances, so that a diagnostic callback that
    // reads the voice list sees the buses of the new mix.
    warn_missing_buses(EventStore::no_file);
    return reloaded;
}

std::expected<void, Error> Context::reload_event_file(std::uint32_t file) noexcept {
    diagnostics_file_ = events_.file_path(file);
    const std::expected<void, Error> reloaded =
        events_.reload(file, DiagnosticSink(&Context::report, this));
    if (reloaded) {
        use_events(file);
    }
    return reloaded;
}

const Piece* Context::piece_with_bus(const Instance& instance) const noexcept {
    const MusicPlace& place = instance.start.music;
    const Piece& piece = events_.music().found_piece(place.piece);
    const bool same_bus = !piece.removed && hash_name(piece.bus_name.view()) == place.bus_name_hash;
    return same_bus ? &piece : nullptr;
}

void Context::use_events(std::uint32_t file) noexcept {
    find_buses(file);
    instances_.change_instances([&](Instance& instance) noexcept {
        if (is_music(instance)) {
            if (const Piece* const piece = piece_with_bus(instance); piece != nullptr) {
                instance.start.voice.bus = piece->bus;
            }
            return;
        }
        if (!has_event(instance)) {
            return;
        }
        const Event& event = events_.found_event(instance.start.rules.event);
        if (event.file == file && !event.removed) {
            take_values(instance, event);
        }
    });
    music_.reload(events_.music(), mixer_.music_state(), file);
    warn_missing_buses(file);
}

void Context::take_values(Instance& instance, const Event& event) noexcept {
    const EventSettings& event_settings = event.settings;
    instance.start.rules.priority = event_settings.priority;
    instance.start.fade_out_frames = seconds_to_frames(event_settings.fade_out_seconds);
    const InstanceParams old = instance.params;
    instance.params = InstanceParams();
    for (const EventParam& param : events_.params(event)) {
        std::span(instance.params.values)[instance.params.count++] =
            reloaded_param(param, std::span(old.values).first(old.count), instance.start_sent);
    }
    instance.curve = evaluate_curves(instance.start.rules.event, instance.params);
    VoicePlan& plan = instance.start.voice;
    plan.volume_db = value_in_range(event_settings.volume_db, plan.volume_place);
    plan.pitch_semitones = value_in_range(event_settings.pitch_semitones, plan.pitch_place);
    plan.bus = event.bus;
    if (plan.spatial) {
        plan.place = evaluate_place(instance.start.rules.event, instance.place);
    }
}

namespace {

// The name of the bus of an event or a piece of music: master when it names
// none.
template <class Owner> std::string_view bus_name_of(const Owner& owner) noexcept {
    return owner.bus_name.size == 0 ? data::master_bus_name : owner.bus_name.view();
}

} // namespace

void Context::find_buses(std::uint32_t file) noexcept {
    const auto find_all = [&](auto owners) noexcept {
        for (auto& owner : owners) {
            if (owner.removed || (file != EventStore::no_file && owner.file != file)) {
                continue;
            }
            const std::uint32_t bus = mix_.bus_index(bus_name_of(owner));
            owner.bus = bus == Mix::no_bus ? 0 : bus;
        }
    };
    find_all(events_.events());
    find_all(events_.music().pieces());
}

void Context::warn_missing_buses(std::uint32_t file) noexcept {
    if (!mix_.loaded()) {
        return;
    }
    const std::string_view load_file = diagnostics_file_;
    const auto warn = [&](auto owners, std::string_view what, std::string_view player) noexcept {
        for (const auto& owner : owners) {
            if (owner.removed || (file != EventStore::no_file && owner.file != file)) {
                continue;
            }
            const std::string_view name = bus_name_of(owner);
            if (mix_.bus_index(name) != Mix::no_bus) {
                continue;
            }
            // The warning is about the event file, also during a mix load.
            diagnostics_file_ = events_.file_path(owner.file);
            report(this, Diagnostic{
                             .severity = Severity::warning,
                             .position = owner.bus_position,
                             .message = MessageBuilder()
                                            .append("the bus '")
                                            .append(name)
                                            .append("' of the ")
                                            .append(what)
                                            .append(" '")
                                            .append(owner.name.view())
                                            .append("' is not in the mix; the ")
                                            .append(player)
                                            .append(" plays on the master bus")
                                            .view(),
                         });
        }
    };
    warn(events_.events(), "event", "event");
    warn(events_.music().pieces(), "piece of music", "music");
    diagnostics_file_ = load_file;
}

std::expected<std::uint64_t, Error> Context::play_event(std::uint32_t event,
                                                        double start_seconds) noexcept {
    // A stream callback runs in the middle of a change of the instances: a
    // play could stop the instance that the change is about, at the limit of
    // its event.
    if (in_host_call() || !std::isfinite(start_seconds) || start_seconds < 0.0) {
        return std::unexpected(Error::invalid_argument);
    }
    const std::expected<Event*, Error> found = events_.event(event);
    if (!found) {
        return std::unexpected(found.error());
    }
    Event& found_event = **found;
    const EventSettings& event_settings = found_event.settings;
    const PlayRules rules{
        .event = event,
        .priority = event_settings.priority,
        .max_instances = event_settings.max_instances,
        .at_limit = event_settings.at_limit,
    };
    SoundSet& set = events_.play_set(found_event);
    const std::span<const Sound* const> variants = events_.variants(set);
    // The plan comes first, so that a play that fails draws no random values
    // and does not move the pick on. The stream that a variant can need is
    // free before the pick, too.
    const bool needs_stream = std::ranges::any_of(variants, [](const Sound* variant) noexcept {
        return variant->data.kind == SourceKind::stream;
    });
    const std::expected<InstancePool::PlayPlan, Error> plan = instances_.plan(rules, needs_stream);
    if (!plan) {
        return std::unexpected(plan.error());
    }
    if (needs_stream && !sources_.has_free_stream()) {
        return std::unexpected(Error::pool_full);
    }
    InstanceStart start{
        .rules = rules,
        .voice = VoicePlan(),
        .fade_out_frames = seconds_to_frames(event_settings.fade_out_seconds),
        .curve = CurveValues(),
        .music = MusicPlace(),
    };
    // Each play copies the start values of the parameters of its event.
    InstanceParams params;
    const std::span<ParamState> states(params.values);
    for (const EventParam& param : events_.params(found_event)) {
        states[params.count++] = ParamState{
            .name_index = param.name_index,
            .kind = param.kind,
            .set = param.set,
            .value = param.start_value,
            .target = param.start_value,
            .speed = smoothing_speed(param),
        };
    }
    SourceTicket source;
    if (!variants.empty()) {
        const PlayValues values = draw_play_values(found_event, set, random_);
        const SoundData& sound = variants[values.variant]->data;
        // can_reserve() checked that this cannot fail.
        const std::expected<SourceTicket, Error> reserved = sources_.reserve(sound);
        if (!reserved) {
            return std::unexpected(reserved.error());
        }
        source = *reserved;
        start.curve = evaluate_curves(event, params);
        start.voice = VoicePlan{
            .sound = &sound,
            // With no marker queue, the voice reaches no markers.
            .markers = pools_.markers.empty() ? std::span<const MarkerPoint>() : sound.markers,
            .volume_db = value_in_range(event_settings.volume_db, values.volume_place),
            .pitch_semitones = value_in_range(event_settings.pitch_semitones, values.pitch_place),
            .volume_place = values.volume_place,
            .pitch_place = values.pitch_place,
            .fade_in_frames = seconds_to_frames(event_settings.fade_in_seconds),
            .range =
                PlayRange{
                    .start_seconds = start_seconds,
                    .loop = event_settings.loop,
                    .points = event_settings.loop_points,
                },
            .loop_exit = event_settings.loop_exit,
            .start_at = event_settings.start_at,
            .loop_exit_fade_seconds = event_settings.loop_exit_fade_seconds,
            .bus = found_event.bus,
            // A new 3D instance is at 0,0,0 until set_instance_place().
            .spatial = found_event.spatial.enabled,
            .place = found_event.spatial.enabled ? evaluate_place(event, SourcePlace())
                                                 : SpatialValues(),
        };
        apply_curve_values(start.voice, start.curve);
    }
    const std::uint64_t handle = instances_.play(*plan, start, params, source);
    use_pool(Pool::instances, instances_.live_count());
    return handle;
}

std::expected<std::uint64_t, Error> Context::play_file(const FilePlay& play) noexcept {
    // The play loads the file, so it cannot come in the middle of another load.
    // A notification callback can call it: the update changes no list of
    // sounds then.
    if (loading_ || destroying_ || in_host_call()) {
        return std::unexpected(Error::invalid_argument);
    }
    std::uint32_t bus = 0;
    if (play.bus != 0) {
        const std::expected<std::uint32_t, Error> index = mix_.index_of_id(play.bus);
        if (!index) {
            return std::unexpected(index.error());
        }
        bus = *index == MixNames::none ? 0 : *index;
    }
    const PlayRules rules;
    const auto find_room = [&](bool needs_stream) noexcept {
        std::expected<InstancePool::PlayPlan, Error> plan = instances_.plan(rules, needs_stream);
        if (plan && needs_stream && !sources_.has_free_stream()) {
            plan = std::unexpected(Error::pool_full);
        }
        return plan;
    };
    // Before the load, so that a play with no room for it does not read the
    // file.
    if (const auto room = find_room(play.mode == data::LoadMode::stream && streams_.available());
        !room) {
        return std::unexpected(room.error());
    }
    loading_ = true;
    const std::string_view outer_file = diagnostics_file_;
    diagnostics_file_ = play.path;
    const std::expected<const Sound*, Error> loaded = events_.find_or_load_file(
        play.path, play.mode, play.loop, DiagnosticSink(&Context::report, this));
    diagnostics_file_ = outer_file;
    loading_ = false;
    if (!loaded) {
        return std::unexpected(loaded.error());
    }
    // The diagnostics callback can play sounds too.
    const SoundData& sound = (*loaded)->data;
    const std::expected<InstancePool::PlayPlan, Error> plan =
        find_room(sound.kind == SourceKind::stream);
    if (!plan) {
        return std::unexpected(plan.error());
    }
    const std::expected<SourceTicket, Error> source = sources_.reserve(sound);
    if (!source) {
        return std::unexpected(source.error());
    }
    InstanceStart start;
    start.rules = rules;
    start.voice.sound = &sound;
    // With no marker queue, the voice reaches no markers.
    start.voice.markers = pools_.markers.empty() ? std::span<const MarkerPoint>() : sound.markers;
    start.voice.volume_db = play.volume_db;
    start.voice.fade_in_frames = seconds_to_frames(play.fade_in_seconds);
    start.voice.range.start_seconds = play.start_seconds;
    start.voice.range.loop = play.loop;
    start.voice.bus = bus;
    apply_curve_values(start.voice, start.curve);
    const std::uint64_t handle = instances_.play(*plan, start, InstanceParams(), *source);
    use_pool(Pool::instances, instances_.live_count());
    return handle;
}

SpatialValues Context::evaluate_place(std::uint32_t event, const SourcePlace& place) noexcept {
    // The event of an instance exists: an event never leaves the store.
    return spatial_values(events_.spatial(events_.found_event(event)), listener_, place,
                          settings_.channel_count, settings_.speed_of_sound);
}

SpatialValues Context::evaluate_place_for(void* user_data, std::uint32_t event,
                                          const SourcePlace& place) noexcept {
    return static_cast<Context*>(user_data)->evaluate_place(event, place);
}

std::expected<void, Error> Context::set_listener(const Listener& listener) noexcept {
    if (in_host_call()) {
        return std::unexpected(Error::invalid_argument);
    }
    next_listener_ = listener;
    listener_changed_ = true;
    return {};
}

std::expected<void, Error> Context::set_instance_place(std::uint64_t instance,
                                                       const SourcePlace& place) noexcept {
    if (in_host_call()) {
        return std::unexpected(Error::invalid_argument);
    }
    if (const std::expected<std::uint32_t, Error> event = instances_.event_of(instance); !event) {
        return std::unexpected(event.error());
    }
    if (!is_finite(place.position) || !is_finite(place.velocity) || !is_finite(place.forward)) {
        return std::unexpected(Error::invalid_argument);
    }
    instances_.set_place(instance, place, spatial_source());
    return {};
}

CurveValues Context::evaluate_curves(std::uint32_t event, const InstanceParams& params) noexcept {
    // The event of an instance exists: an event never leaves the store.
    const Event& found = events_.found_event(event);
    return rakit::audio::evaluate_curves(
        events_.curves(found),
        [this](const EventCurve& curve) noexcept { return events_.points(curve); }, params);
}

CurveValues Context::evaluate_for(void* user_data, std::uint32_t event,
                                  const InstanceParams& params) noexcept {
    return static_cast<Context*>(user_data)->evaluate_curves(event, params);
}

std::expected<std::uint32_t, Error> Context::find_param(std::string_view name) const noexcept {
    const std::uint32_t index = events_.param_names().find(name);
    if (index == ParamNames::not_found || !events_.has_param(index)) {
        return std::unexpected(Error::not_found);
    }
    return index + 1;
}

std::expected<std::uint32_t, Error>
Context::find_param_value(std::uint32_t param, std::string_view name) const noexcept {
    const ParamNames& names = events_.param_names();
    if (param == 0 || param > names.param_count()) {
        return std::unexpected(Error::invalid_argument);
    }
    const std::uint32_t value = names.find_value(param - 1, name);
    if (value == ParamNames::not_found || !events_.has_param_value(param - 1, value)) {
        return std::unexpected(Error::not_found);
    }
    // Value numbers start at 1, as ids do, so that 0 is never one.
    return value + 1;
}

std::expected<Context::ParamValue, Error> Context::checked_param(std::span<const EventParam> params,
                                                                 std::uint32_t param,
                                                                 double value) const noexcept {
    if (param == 0 || param > events_.param_names().param_count()) {
        return std::unexpected(Error::invalid_argument);
    }
    std::uint32_t index = 0;
    while (index < params.size() && params[index].name_index != param - 1) {
        ++index;
    }
    if (index == params.size()) {
        return std::unexpected(Error::not_found);
    }
    const EventParam* found = &params[index];
    if (found->kind == ParamKind::number) {
        // The game gives a float: an end of the range counts as the float
        // that is nearest to it.
        const auto low = static_cast<double>(static_cast<float>(found->min));
        const auto high = static_cast<double>(static_cast<float>(found->max));
        if (std::isnan(value) || value < low || value > high) {
            return std::unexpected(Error::invalid_argument);
        }
        return ParamValue{.index = index, .value = std::clamp(value, found->min, found->max)};
    }
    const std::span<const std::uint32_t> values = events_.values(*found);
    for (std::size_t position = 0; position < values.size(); ++position) {
        if (static_cast<double>(values[position] + 1) == value) {
            return ParamValue{.index = index, .value = static_cast<double>(position)};
        }
    }
    return std::unexpected(Error::invalid_argument);
}

std::expected<void, Error> Context::set_event_param(std::uint32_t event, std::uint32_t param,
                                                    double value) noexcept {
    if (in_host_call()) {
        return std::unexpected(Error::invalid_argument);
    }
    const std::expected<Event*, Error> found = events_.event(event);
    if (!found) {
        return std::unexpected(found.error());
    }
    const std::expected<ParamValue, Error> checked =
        checked_param(events_.params(**found), param, value);
    if (!checked) {
        return std::unexpected(checked.error());
    }
    EventParam& changed = events_.params(**found)[checked->index];
    changed.start_value = checked->value;
    changed.set = true;
    return {};
}

std::expected<void, Error> Context::set_instance_param(std::uint64_t instance, std::uint32_t param,
                                                       double value) noexcept {
    if (in_host_call()) {
        return std::unexpected(Error::invalid_argument);
    }
    const std::expected<std::uint32_t, Error> event = instances_.event_of(instance);
    if (!event) {
        return std::unexpected(event.error());
    }
    // A file by its path has no parameters.
    const std::span<const EventParam> params =
        *event != 0 ? events_.params(events_.found_event(*event)) : std::span<EventParam>();
    const std::expected<ParamValue, Error> checked = checked_param(params, param, value);
    if (!checked) {
        return std::unexpected(checked.error());
    }
    instances_.set_param(instance, checked->index, checked->value, curve_source());
    return {};
}

std::expected<void, Error> Context::update(double delta_seconds) noexcept {
    if (updating_) {
        return std::unexpected(Error::invalid_argument);
    }
    updating_ = true;
    game_time_ += delta_seconds;
    sources_.update();
    mix_.release_unused(mixer_.graphs_taken());
    if (debug_changed_) {
        Command command;
        command.type = CommandType::set_debug;
        command.debug = next_debug_;
        debug_changed_ = !commands_.push(command);
    }
    if (mono_changed_) {
        Command command;
        command.type = CommandType::set_mono;
        command.mono = next_mono_;
        mono_changed_ = !commands_.push(command);
    }
    // The new buses and pauses go first, so that no start names a bus that
    // the audio thread does not know yet.
    const bool buses_sent = mix_.send_commands(commands_);
    // The values of the ducking and the snapshots go after the instances.
    // When those filled the queue, the values go first once, so that neither
    // of the two waits for long.
    const bool values_first = values_wait_ && buses_sent;
    if (values_first) {
        mix_.send_values(commands_);
    }
    instances_.step_params(delta_seconds, curve_source());
    if (listener_changed_) {
        listener_ = next_listener_;
    }
    instances_.update_places(listener_changed_, spatial_source());
    listener_changed_ = false;
    const std::span<const float> bus_gains = mix_.find_bus_gains();
    music_.update(events_.music(), mixer_.music_state(), delta_seconds);
    instances_.update(game_time_, buses_sent, bus_gains);
    if (mix_.has_ducking()) {
        // After the starts and the stops of this update, so that the ducking
        // moves from the first frame of a sound.
        instances_.find_playing_buses(playing_buses_, bus_gains);
        mix_.step_ducking(playing_buses_, delta_seconds);
    }
    mix_.step_snapshots(delta_seconds);
    const bool values_sent = buses_sent && mix_.send_values(commands_);
    values_wait_ = !values_sent && !values_first;
    // The streams that opened read their markers: their warnings come now,
    // when no change of the instances is in progress.
    sources_.report_stream_problems(&Context::report_stream, this);
    plugins_.report_misuse(&Context::report_plugin, this);
    // The update read the "finished" values of the voices, which the audio
    // thread writes after the markers of the voice: each marker of an
    // instance comes before its "ended" notification.
    notify_markers();
    const rkau_notification_callback& callback = settings_.notifications;
    instances_.notify_ended([&callback](std::uint64_t instance, std::uint32_t event) noexcept {
        if (callback.notify == nullptr) {
            return;
        }
        const rkau_notification notification{
            .struct_size = sizeof(rkau_notification),
            .type = RKAU_NOTIFICATION_ENDED,
            .instance = instance,
            .event = event,
            .marker_id = 0,
            .marker_position = 0,
            .marker_length = 0,
            .marker_name = "",
            .marker_name_length = 0,
        };
        callback.notify(callback.user_data, &notification);
    });
    // The instances that ended do not use their sounds any more. The
    // diagnostics callback of a load can call this function: the load still uses
    // its sounds then. The host gets its files back here, and it must not load a
    // sound in that call: the lists of sounds change.
    if (!loading_) {
        loading_ = true;
        events_.release_unused_sounds(
            [this](const SoundData& data) noexcept { return instances_.uses_sound(data); });
        loading_ = false;
    }
    track_pools();
    updating_ = false;
    return {};
}

void Context::measure_pools() noexcept {
    const auto set = [this](Pool pool, std::size_t size, std::size_t bytes) noexcept {
        PoolUse& use = std::span(pool_use_)[static_cast<std::size_t>(pool)];
        use.size = static_cast<std::uint32_t>(size);
        use.bytes = bytes;
    };
    set(Pool::instances, pools_.instances.size(),
        pools_.instances.size_bytes() + pools_.ranks.size_bytes());
    set(Pool::voices, settings_.max_voices, pools_.voices.size_bytes());
    set(Pool::commands, pools_.commands.size(), pools_.commands.size_bytes());
    set(Pool::decoders, pools_.free_decoders.size(),
        pools_.decoders.size_bytes() + pools_.free_decoders.size_bytes());
    set(Pool::streams, pools_.streams.size(),
        pools_.streams.size_bytes() + pools_.readers.size_bytes() + pools_.blocks.size_bytes() +
            pools_.rings.size_bytes() + pools_.stream_decoders.size_bytes() +
            pools_.stream_markers.size_bytes());
    set(Pool::markers, pools_.markers.size(), pools_.markers.size_bytes());
}

void Context::use_pool(Pool pool, std::uint32_t used) noexcept {
    PoolUse& use = std::span(pool_use_)[static_cast<std::size_t>(pool)];
    use.used = used;
    use.peak_used = std::max(use.peak_used, used);
}

void Context::track_pools() noexcept {
    use_pool(Pool::instances, instances_.live_count());
    use_pool(Pool::voices, instances_.voice_count());
    use_pool(Pool::commands, commands_.size());
    use_pool(Pool::decoders, sources_.used_decoders());
    use_pool(Pool::streams, sources_.used_streams());
}

void Context::notify_markers() noexcept {
    const rkau_notification_callback& callback = settings_.notifications;
    // The markers that wait now: a callback can play sounds whose markers
    // come at the next update.
    use_pool(Pool::markers, markers_.size());
    MarkerReached reached;
    while (callback.notify != nullptr && markers_.pop(reached)) {
        const codec::WavMarker& marker = *reached.marker;
        const rkau_notification notification{
            .struct_size = sizeof(rkau_notification),
            .type = static_cast<rkau_notification_type>(reached.end ? RKAU_NOTIFICATION_MARKER_END
                                                                    : RKAU_NOTIFICATION_MARKER),
            .instance = reached.instance,
            .event = reached.event,
            .marker_id = marker.id,
            .marker_position = reached.end ? marker.position + marker.length : marker.position,
            .marker_length = marker.length,
            .marker_name = marker.name.data(),
            .marker_name_length = marker.name.size(),
        };
        callback.notify(callback.user_data, &notification);
    }
}

std::expected<void, Error> Context::stop_instance(std::uint64_t instance,
                                                  float fade_seconds) noexcept {
    return find_stop_fade(fade_seconds).and_then([&](StopRequest stop) noexcept {
        return instances_.stop(instance, stop.fade_frames, stop.event_fade);
    });
}

std::expected<void, Error> Context::play_music(std::uint32_t music,
                                               std::uint32_t section) noexcept {
    if (in_host_call()) {
        return std::unexpected(Error::invalid_argument);
    }
    const std::expected<void, Error> played =
        music_.play(events_.music(), mixer_.music_state(), music, section);
    use_pool(Pool::instances, instances_.live_count());
    return played;
}

std::expected<void, Error> Context::stop_music(float fade_seconds) noexcept {
    const std::expected<StopRequest, Error> stop = find_stop_fade(fade_seconds);
    if (!stop || stop->event_fade) {
        return std::unexpected(Error::invalid_argument);
    }
    music_.stop(stop->fade_frames);
    return {};
}

std::expected<HeardBeat, Error> Context::heard_beat(std::uint64_t time) const noexcept {
    const BeatClock& clock = mixer_.beat_clock();
    if (!clock.has_clock()) {
        return std::unexpected(Error::invalid_argument);
    }
    HeardBeat heard = clock.beat_at(time, output_delay_seconds_);
    if (heard.next_section == 0) {
        heard.next_section = music_.waiting_section(heard.last_group);
    }
    return heard;
}

std::expected<void, Error> Context::set_music_param(std::uint32_t music, std::uint32_t param,
                                                    double value) noexcept {
    if (in_host_call()) {
        return std::unexpected(Error::invalid_argument);
    }
    MusicStore& store = events_.music();
    const std::expected<const Piece*, Error> piece = store.piece(music);
    if (!piece) {
        return std::unexpected(piece.error());
    }
    const std::expected<ParamValue, Error> checked =
        checked_param(store.params(**piece), param, value);
    if (!checked) {
        return std::unexpected(checked.error());
    }
    // The update moves the value.
    MusicStore::set_value(store.found_piece(music), checked->index, checked->value);
    return {};
}

std::expected<void, Error> Context::end_instance_loop(std::uint64_t instance) noexcept {
    if (in_host_call()) {
        return std::unexpected(Error::invalid_argument);
    }
    return instances_.end_loop(instance);
}

std::expected<void, Error> Context::set_instance_paused(std::uint64_t instance,
                                                        bool paused) noexcept {
    if (in_host_call()) {
        return std::unexpected(Error::invalid_argument);
    }
    return instances_.set_paused(instance, paused);
}

std::expected<void, Error> Context::stop_bus(std::uint32_t bus, float fade_seconds) noexcept {
    const std::expected<StopRequest, Error> stop = find_stop_fade(fade_seconds);
    if (!stop) {
        return std::unexpected(stop.error());
    }
    std::array<bool, data::max_buses> buses{};
    return mix_.find_buses_below(bus, buses).transform([&] noexcept {
        instances_.stop_buses(buses, stop->fade_frames, stop->event_fade);
        music_.stop_buses(events_.music(), buses);
    });
}

std::expected<Context::StopRequest, Error>
Context::find_stop_fade(float fade_seconds) const noexcept {
    if (in_host_call()) {
        return std::unexpected(Error::invalid_argument);
    }
    if (fade_seconds == RKAU_FADE_EVENT) {
        return StopRequest{.fade_frames = 0, .event_fade = true};
    }
    if (!std::isfinite(fade_seconds) || fade_seconds < 0.0F) {
        return std::unexpected(Error::invalid_argument);
    }
    return StopRequest{
        .fade_frames = seconds_to_frames(static_cast<double>(fade_seconds)),
        .event_fade = false,
    };
}

std::uint32_t Context::seconds_to_frames(double seconds) const noexcept {
    return frames_of_seconds(seconds, settings_.sample_rate);
}

std::expected<void, Error> Context::enable_debug(DebugSettings settings) noexcept {
    if ((settings.flags & RKAU_DEBUG_BUS_LEVELS) != 0 && meter_ == nullptr) {
        const std::expected<BusMeter*, Error> meter =
            allocator_.create<BusMeter>(RKAU_MEMORY_TAG_CONTEXT, settings_.channel_count,
                                        debug_window_frames(settings_.sample_rate));
        if (!meter) {
            return std::unexpected(meter.error());
        }
        meter_ = *meter;
    }
    settings.meter = meter_;
    next_debug_ = settings;
    debug_changed_ = true;
    return {};
}

std::expected<BusMeter::Levels, Error> Context::bus_levels(std::uint32_t bus_id) const noexcept {
    const std::expected<std::uint32_t, Error> index = mix_.index_of_id(bus_id);
    if (!index) {
        return std::unexpected(index.error());
    }
    const std::expected<std::uint32_t, Error> graph = mix_.graph_number();
    if (meter_ == nullptr || !graph) {
        return BusMeter::Levels();
    }
    // A bus that is not in the mix has the index MixNames::none, for which
    // the meter has no levels.
    return meter_->levels(*index, *graph);
}

Context::DebugVoice Context::debug_voice(std::uint32_t index,
                                         std::span<const float> bus_gains) const noexcept {
    const Instance& instance = instances_.at(index);
    const InstancePool::DebugValues values = instances_.debug_values(index, bus_gains);
    const std::uint32_t event = instance.start.rules.event;
    const std::uint32_t bus = instance.start.voice.bus;
    const bool known_bus = bus < mix_.bus_count();
    std::string_view name = instance.start.voice.sound != nullptr ? instance.start.voice.sound->path
                                                                  : std::string_view();
    if (has_event(instance)) {
        name = events_.found_event(event).name.view();
    } else if (is_music(instance)) {
        name = events_.music().found_piece(instance.start.music.piece).name.view();
    }
    DebugVoice voice{
        .handle = values.handle,
        .state = values.state,
        .event = event,
        .event_name = name,
        .bus = known_bus ? mix_.bus_id(bus) : 0,
        .bus_name = known_bus ? mix_.bus_name(bus) : std::string_view(),
        .priority = instance.start.rules.priority,
        .spatial = instance.start.voice.spatial,
        .loudness = values.loudness,
        .play_seconds = 0.0,
        .position = instance.start.voice.spatial ? instance.place.position : Vector3(),
    };
    if ((next_debug_.flags & RKAU_DEBUG_PLAY_POSITIONS) != 0) {
        voice.play_seconds = instances_.play_position_at(index);
    }
    return voice;
}

void Context::render(float* out_frames, std::uint32_t frame_count) noexcept {
    // The mixer works in blocks of a fixed size, so that its work memory has a
    // fixed size too. Block by block, the sample count of one call can never
    // be too large for size_t, also when size_t has 32 bits.
    const std::size_t channels = settings_.channel_count;
    const std::uint32_t total_frames = frame_count;
    mixer_.start_call(total_frames);
    while (frame_count > 0) {
        const std::uint32_t frames = std::min(frame_count, block_frames);
        const std::span<float> block(out_frames, frames * channels);
        std::ranges::fill(block, 0.0F);
        mixer_.render_block(block.data(), frames);
        out_frames += block.size();
        frame_count -= frames;
    }
    mixer_.finish_call(total_frames);
}

void Context::report_stream(void* user_data, std::string_view path,
                            std::string_view message) noexcept {
    auto* self = static_cast<Context*>(user_data);
    self->diagnostics_file_ = path;
    report(self, Diagnostic{.severity = Severity::warning, .position = {}, .message = message});
    self->diagnostics_file_ = {};
}

void Context::report_plugin(void* user_data, std::string_view message) noexcept {
    report(user_data,
           Diagnostic{.severity = Severity::warning, .position = {}, .message = message});
}

void Context::report(void* user_data, const Diagnostic& diagnostic) noexcept {
    const auto* self = static_cast<const Context*>(user_data);
    const rkau_diagnostic_callback& callback = self->settings_.diagnostics;
    if (callback.report == nullptr) {
        return;
    }
    const rkau_diagnostic host_diagnostic{
        .struct_size = sizeof(rkau_diagnostic),
        // A cast, because MSVC rejects the narrowing from the type of a C
        // enum constant in a braced initializer.
        .severity = static_cast<rkau_severity>(
            diagnostic.severity == Severity::error ? RKAU_SEVERITY_ERROR : RKAU_SEVERITY_WARNING),
        .file = self->diagnostics_file_.data(),
        .file_length = self->diagnostics_file_.size(),
        .line = diagnostic.position.line,
        .column = diagnostic.position.column,
        .message = diagnostic.message.data(),
        .message_length = diagnostic.message.size(),
    };
    callback.report(callback.user_data, &host_diagnostic);
}

} // namespace rakit::audio
