#pragma once

#include "codec/vorbis.hpp"
#include "codec/vorbis_file.hpp"
#include "codec/wav.hpp"
#include "codec/wav_markers.hpp"
#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/event_settings.hpp"
#include "core/host_allocator.hpp"
#include "core/markers.hpp"
#include "core/name_index.hpp"
#include "core/panner.hpp"
#include "core/param_names.hpp"
#include "core/parameters.hpp"
#include "core/stream_calls.hpp"
#include "core/voice_source.hpp"
#include "data/event_reader.hpp"
#include "rakit_audio.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio {

// Text in memory from the host allocator.
struct OwnedText {
    char* data = nullptr;
    std::size_t size = 0;

    [[nodiscard]] std::string_view view() const noexcept { return {data, size}; }
};

// The ways a sound file can fail to load.
enum class SoundProblem : std::uint8_t {
    none,
    // The host file interface did not give the file.
    unreadable,
    // The decoder did not accept the file; `Sound::reason` says why.
    undecodable,
};

// A sound file in one load mode. Its address never changes, so that the
// mixer can keep a pointer to its data while the game thread loads more
// files. A file that failed stays too, so that each event of one load that
// names it gets the warning but the host gives it once. A later load asks
// the host again.
struct Sound {
    // The samples of the decoded mode, and of a PCM or float WAV file in the
    // compressed mode.
    codec::DecodedSound decoded;
    // The bytes of a Vorbis file or an IMA ADPCM WAV file in the compressed
    // mode, from the host file interface. The host gets them back when the
    // context is destroyed.
    std::string_view file;
    // The Vorbis file in `file`.
    codec::VorbisFile vorbis;
    // The samples of an IMA ADPCM WAV file in the compressed mode, in `file`.
    ImaSound ima;
    // The markers of a WAV file in the decoded or the compressed mode, and
    // their points.
    codec::WavMarkers markers;
    MarkerPoints marker_points;
    // The load mode (one character, see mode_key()) and then the path that
    // the host got: the key of the sound, so that one file in two modes is
    // two sounds.
    OwnedText key;
    // What a play of the sound uses. It points into this sound.
    SoundData data;
    SoundProblem problem = SoundProblem::none;
    // Static text from the decoder, for an undecodable file.
    std::string_view reason;
    // The load that last asked the host for the file.
    std::uint32_t load_number = 0;

    // The path without the mode.
    [[nodiscard]] std::string_view path() const noexcept {
        return key.size == 0 ? std::string_view() : key.view().substr(1);
    }
};

// The host interfaces and settings that the loads of sounds use.
struct SoundSettings {
    rkau_file_interface files{};
    StreamCalls* streams = nullptr;
    // The work memory of a Vorbis decoder (rkau_context_desc).
    std::size_t decoder_memory_size = 0;
};

// The variants of one sound set, and the state of its pick on the game
// thread.
struct SoundSet {
    // The value of last_variant before the first pick.
    static constexpr std::uint32_t no_variant = 0xFFFFFFFFU;

    // The variants whose sound file loaded: `variant_count` items of the
    // variant list of the store from `first_variant`. 0 when the set plays
    // no sound.
    std::uint32_t first_variant = 0;
    std::uint32_t variant_count = 0;
    // The last variant that played, and the next one of a sequence.
    std::uint32_t last_variant = no_variant;
    std::uint32_t next_variant = 0;
};

// One game parameter of an event.
struct EventParam {
    // The index of the name of the parameter in ParamNames: the parameter
    // id minus 1.
    std::uint32_t name_index = 0;
    ParamKind kind = ParamKind::number;
    double min = 0.0;
    double max = 0.0;
    double smoothing_seconds = 0.0;
    // The value that each play copies: the default, or the value of
    // rkau_event_set_param. For a named parameter, the index of the value in
    // its values.
    double start_value = 0.0;
    // The value numbers (ParamNames) of a named parameter, in file order:
    // `value_count` items of the value list of the store from
    // `first_value`.
    std::uint32_t first_value = 0;
    std::uint32_t value_count = 0;
};

struct Event {
    // The value of set_param for an event with no sound sets.
    static constexpr std::uint32_t no_param = 0xFFFFFFFFU;

    OwnedText name;
    EventSettings settings;
    // The variants of `sounds`.
    SoundSet sounds;
    // The bus name from the event file, empty for the master bus, and
    // where the name is in that file.
    OwnedText bus_name;
    SourcePosition bus_position{};
    // The index of the event file in the files of the store.
    std::uint32_t file = 0;
    // The index of the bus in the bus graph, which the context sets from the
    // bus name.
    std::uint32_t bus = 0;
    // The parameters: `param_count` items of the parameter list of the
    // store from `first_param`, in file order.
    std::uint32_t first_param = 0;
    std::uint32_t param_count = 0;
    // The curves: `curve_count` items of the curve list of the store from
    // `first_curve`.
    std::uint32_t first_curve = 0;
    std::uint32_t curve_count = 0;
    // The index of the named parameter that picks the sound set, or
    // no_param. Its sound sets are one item for each of its values in the
    // set list of the store from `first_set`; a set with no variant plays
    // `sounds`.
    std::uint32_t set_param = no_param;
    std::uint32_t first_set = 0;
    // The 3D settings. Its attenuation points are items of the point list
    // of the store.
    data::SpatialDefinition spatial;
};

// The loaded event files: their events and the sounds that the events use.
// Only the game thread uses it.
class EventStore {
  public:
    EventStore(const HostAllocator& allocator, const SoundSettings& settings) noexcept;
    ~EventStore();
    EventStore(const EventStore&) = delete;
    EventStore& operator=(const EventStore&) = delete;
    EventStore(EventStore&&) = delete;
    EventStore& operator=(EventStore&&) = delete;

    // Loads the event file at `path` and the sound files of its events
    // through the host interfaces. It gives each warning and error about the
    // file to `sink`. On failure, nothing changes. Gives
    // Error::invalid_argument when the path is loaded already or there is
    // no file interface, Error::file_read when the host cannot give the
    // file, Error::invalid_file when the file has an error, and
    // Error::out_of_memory.
    [[nodiscard]] std::expected<void, Error> load(std::string_view path,
                                                  const DiagnosticSink& sink) noexcept;

    // The id of the event with `name`: its index plus 1, so that 0 is never
    // an id.
    [[nodiscard]] std::expected<std::uint32_t, Error> find(std::string_view name) const noexcept;

    // The event with `event_id`, or Error::invalid_argument for an id that
    // find() never gave.
    [[nodiscard]] std::expected<Event*, Error> event(std::uint32_t event_id) noexcept;

    // The event with `event_id`, an id that find() gave.
    [[nodiscard]] Event& found_event(std::uint32_t event_id) noexcept {
        return events_[event_id - 1];
    }

    // All events, in load order.
    [[nodiscard]] std::span<Event> events() noexcept { return events_.span(); }

    // The path of the event file of `event`.
    [[nodiscard]] std::string_view file_path(const Event& event) const noexcept {
        return files_[event.file].view();
    }

    // The sounds of the variants of `set`, in file order.
    [[nodiscard]] std::span<const Sound* const> variants(const SoundSet& set) const noexcept {
        return variants_.span().subspan(set.first_variant, set.variant_count);
    }

    // The sound set that a play of `event` uses: the set of the start value
    // of its sound set parameter, or `sounds`.
    [[nodiscard]] SoundSet& play_set(Event& event) noexcept;

    [[nodiscard]] std::span<EventParam> params(const Event& event) noexcept {
        return params_.span().subspan(event.first_param, event.param_count);
    }
    // The value numbers of the named parameter `param`.
    [[nodiscard]] std::span<const std::uint32_t> values(const EventParam& param) const noexcept {
        return value_numbers_.span().subspan(param.first_value, param.value_count);
    }
    [[nodiscard]] std::span<const EventCurve> curves(const Event& event) const noexcept {
        return curves_.span().subspan(event.first_curve, event.curve_count);
    }
    [[nodiscard]] std::span<const CurvePoint> points(const EventCurve& curve) const noexcept {
        return points_.span().subspan(curve.first_point, curve.point_count);
    }

    // The 3D settings of `event`, with its attenuation points.
    [[nodiscard]] SpatialSettings spatial(const Event& event) const noexcept {
        const data::SpatialDefinition& spatial = event.spatial;
        return SpatialSettings{
            .attenuation =
                Attenuation{
                    .kind = spatial.attenuation,
                    .min_distance = spatial.min_distance,
                    .max_distance = spatial.max_distance,
                    .points = points_.span().subspan(spatial.first_point, spatial.point_count),
                },
            .doppler = spatial.doppler,
            .cone = spatial.cone,
        };
    }

    // The names of the parameters of all loaded events.
    [[nodiscard]] const ParamNames& param_names() const noexcept { return param_names_; }

  private:
    [[nodiscard]] std::expected<OwnedText, Error> copy_text(std::string_view text) const noexcept;
    void release_text(OwnedText& text) const noexcept;
    [[nodiscard]] std::expected<const Sound*, Error>
    find_or_load_sound(std::string_view event_file, data::LoadMode mode,
                       const data::VariantDefinition& variant, const DiagnosticSink& sink) noexcept;
    // Reads the sound with `key` (mode and path) into `sound`. A file that
    // the host cannot give or the decoder does not take sets the problem of
    // the sound; only Error::out_of_memory fails.
    [[nodiscard]] std::expected<void, Error> read_sound(std::string_view key,
                                                        Sound& sound) noexcept;
    [[nodiscard]] std::expected<void, Error>
    read_vorbis(std::string_view bytes, data::LoadMode mode, Sound& sound) noexcept;
    // The setup for the Vorbis file `bytes`: one that fits, or a new one.
    [[nodiscard]] std::expected<const codec::VorbisSetup*, codec::VorbisFailure>
    find_or_make_setup(std::string_view bytes) noexcept;
    // Keeps the IMA ADPCM WAV file `bytes` for the compressed mode in
    // `sound`. False when the file is not an IMA ADPCM file that can play:
    // the decoded mode then reads it.
    [[nodiscard]] static bool read_ima(std::string_view bytes, Sound& sound) noexcept;
    // Gives a warning for each kind of problem that the markers of `sound`
    // had, at the variant that names the sound.
    static void report_marker_problems(const Sound& sound, const data::VariantDefinition& variant,
                                       const DiagnosticSink& sink) noexcept;
    // Reads the markers of the WAV file `bytes` of `frame_count` frames
    // into `sound`. Only Error::out_of_memory fails.
    [[nodiscard]] std::expected<void, Error>
    read_markers(std::string_view bytes, std::uint64_t frame_count, Sound& sound) const noexcept;
    // Gives the memory and the host file of a sound back, and leaves a
    // failed sound with its key.
    void clear_sound(Sound& sound) const noexcept;
    void destroy_sound(Sound* sound) noexcept;
    // A new event of `definition` with its own copies of its names. Its
    // first variant is the next item of the variant list, and its file is
    // the next item of the file list.
    [[nodiscard]] std::expected<Event, Error>
    make_event(const data::EventDefinition& definition) const noexcept;
    // Adds the parameters, curves and sound sets of `definition` to `event`
    // and loads its sounds. On failure, undo_load() removes what it added.
    [[nodiscard]] std::expected<void, Error>
    load_event(std::string_view path, const data::EventDefinition& definition,
               const data::EventFileDefinition& definitions, Event& event,
               const DiagnosticSink& sink) noexcept;
    // Adds the parameters and curves of `definition` to `event`, with the
    // names of its parameters. Call add_events() first, which reserves the
    // room. Gives Error::invalid_file, with an error to `sink`, for a
    // parameter name that has the other kind in another event.
    [[nodiscard]] std::expected<void, Error>
    add_params(const data::EventDefinition& definition,
               const data::EventFileDefinition& definitions, Event& event,
               const DiagnosticSink& sink) noexcept;
    // Loads the variants of `paths` into `set`.
    [[nodiscard]] std::expected<void, Error>
    load_set(std::string_view path, data::LoadMode mode,
             std::span<const data::VariantDefinition> paths, SoundSet& set,
             const DiagnosticSink& sink) noexcept;
    // The sizes of the lists before a load, for undo_load().
    struct LoadMark {
        std::size_t variants = 0;
        std::size_t sounds = 0;
        std::size_t setups = 0;
        std::size_t params = 0;
        std::size_t values = 0;
        std::size_t curves = 0;
        std::size_t points = 0;
        std::size_t sets = 0;
        ParamNames::Mark names;
    };
    // Removes the events, variants, sounds, parameters, curves and sets that
    // a failed load added, and undoes its reads of older sounds.
    void undo_load(std::span<Event> added, const LoadMark& mark) noexcept;
    [[nodiscard]] std::expected<Sound*, Error> add_sound(std::string_view key,
                                                         Sound&& sound) noexcept;
    [[nodiscard]] std::expected<void, Error>
    add_events(std::string_view path, const data::EventFileDefinition& definitions,
               const DiagnosticSink& sink) noexcept;

    // The name of an event and the path of a sound, for the indexes.
    struct EventName {
        const Array<Event>* events;
        std::string_view operator()(std::uint32_t position) const noexcept {
            return (*events)[position].name.view();
        }
    };
    struct SoundPath {
        const Array<Sound*>* sounds;
        std::string_view operator()(std::uint32_t position) const noexcept {
            return (*sounds)[position]->key.view();
        }
    };

    HostAllocator allocator_;
    SoundSettings settings_;
    // The setup tables of the Vorbis files, one for each kind of encoder
    // settings. They stay until the destroy: few games have more than a few
    // kinds.
    Array<codec::VorbisSetup*> setups_;
    Array<Sound*> sounds_;
    Array<Event> events_;
    // The variants of all events.
    Array<const Sound*> variants_;
    Array<OwnedText> files_;
    Array<EventParam> params_;
    // The value numbers of the named parameters.
    Array<std::uint32_t> value_numbers_;
    Array<EventCurve> curves_;
    Array<CurvePoint> points_;
    Array<SoundSet> sets_;
    ParamNames param_names_;
    NameIndex<EventName> event_names_;
    NameIndex<SoundPath> sound_paths_;
    // Counts the loads, for Sound::load_number.
    std::uint32_t load_count_ = 0;
};

} // namespace rakit::audio
