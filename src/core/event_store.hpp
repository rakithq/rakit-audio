#pragma once

#include "codec/mp3_file.hpp"
#include "codec/vorbis.hpp"
#include "codec/vorbis_file.hpp"
#include "codec/wav.hpp"
#include "codec/wav_markers.hpp"
#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/event_settings.hpp"
#include "core/host_allocator.hpp"
#include "core/loop_points.hpp"
#include "core/markers.hpp"
#include "core/music_store.hpp"
#include "core/name_index.hpp"
#include "core/owned_text.hpp"
#include "core/panner.hpp"
#include "core/param_names.hpp"
#include "core/parameters.hpp"
#include "core/plugins.hpp"
#include "core/stream_calls.hpp"
#include "core/stream_ending.hpp"
#include "core/stream_places.hpp"
#include "core/voice_source.hpp"
#include "core/vorbis_search.hpp"
#include "data/event_reader.hpp"
#include "data/music_reader.hpp"
#include "data/param_reader.hpp"
#include "data/sound_keys.hpp"
#include "rakit_audio.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio {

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
// the host again. A sound file that changed is a new sound.
struct Sound {
    // The samples of the decoded mode, and of a PCM or float WAV file in the
    // compressed mode.
    codec::DecodedSound decoded;
    // The bytes of a Vorbis file, an MP3 file or an IMA ADPCM WAV file in the
    // compressed mode, from the host file interface. The host gets them back
    // when the sound is destroyed.
    std::string_view file;
    // The Vorbis file in `file`.
    codec::VorbisFile vorbis;
    // The MP3 file in `file`, with 0 channels for another file.
    codec::Mp3File mp3;
    // The samples of an IMA ADPCM WAV file in the compressed mode, in `file`.
    ImaSound ima;
    // The file of a decoder plug-in in the compressed mode, in `file`.
    PluginSound plugin;
    // The markers of a WAV file in the decoded or the compressed mode, and
    // their points.
    codec::WavMarkers markers;
    MarkerPoints marker_points;
    // The loop points of a WAV or an Ogg Vorbis file in the decoded or the
    // compressed mode.
    LoopPoints loop;
    // The endings of the loops of a stream, a list.
    StreamEnding* endings = nullptr;
    // The places of the MP3 frames of a stream that loops, else null.
    StreamPlaces* places = nullptr;
    // What the plays of a stream know about the length of its Ogg Vorbis file.
    VorbisLength vorbis_length;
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
    // The setup tables of the file in `vorbis`, or null.
    const codec::VorbisSetup* setup = nullptr;
    // Work value of EventStore::drop_sounds().
    bool named = false;
    // For the sound of a file by its path: the next play loads the file again.
    bool outdated = false;
    // Work value of EventStore::report_layer_problems().
    bool reported = false;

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
    // The decoder plug-ins, and the bytes of a decoder slot for one of their
    // voices.
    const PluginRegistry* plugins = nullptr;
    std::size_t plugin_slot_size = 0;
    // The bytes of the ring of a stream.
    std::size_t stream_ring_size = 0;
    std::uint32_t max_streams = 0;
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

struct Event {
    // The value of set_param for an event with no sound sets.
    static constexpr std::uint32_t no_param = 0xFFFFFFFFU;

    OwnedText name;
    // The event file does not have the event any more. The event keeps its
    // place, so that its id is for the same name when it is back, and its
    // parameters, curves and 3D settings for the instances that still play.
    bool removed = false;
    // The load that gave the event (EventStore::load_count_).
    std::uint32_t load_number = 0;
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
    // of the store. An event that is no 3D event any more keeps the last
    // ones for the 3D instances that still play.
    data::SpatialDefinition spatial;
};

// True for a sound file with no frames. The length of a stream is not known
// before it opens.
[[nodiscard]] inline bool is_empty(const Sound& sound) noexcept {
    return sound.data.kind != SourceKind::stream && length_of(sound.data).frame_count == 0;
}

// A sound that an event file names and that cannot play. Its event file
// loads again when the sound file changes.
struct MissingSound {
    Sound* sound = nullptr;
    std::uint32_t file = 0;
};

// The lists that the events of a store share: each event has items of them
// one after the other.
struct EventLists {
    explicit EventLists(const HostAllocator& allocator) noexcept;

    // Makes room for all items of `first` and of `second`.
    [[nodiscard]] std::expected<void, Error> reserve_for(const EventLists& first,
                                                         const EventLists& second) noexcept;
    void swap(EventLists& other) noexcept;

    // The variants of all events.
    Array<Sound*> variants;
    Array<EventParam> params;
    // The value numbers of the named parameters.
    Array<std::uint32_t> value_numbers;
    Array<EventCurve> curves;
    Array<CurvePoint> points;
    Array<SoundSet> sets;
    Array<MissingSound> missing;
};

// The loaded event files: their events, their music, and the sounds that both
// use. And the sounds of the files that play by their path. Only the game
// thread uses it.
class EventStore {
  public:
    EventStore(const HostAllocator& allocator, const SoundSettings& settings) noexcept;
    ~EventStore();
    EventStore(const EventStore&) = delete;
    EventStore& operator=(const EventStore&) = delete;
    EventStore(EventStore&&) = delete;
    EventStore& operator=(EventStore&&) = delete;

    // The result of find_file() for another path.
    static constexpr std::uint32_t no_file = 0xFFFFFFFFU;

    // Loads the event file at `path` and the sound files that it names
    // through the host interfaces. It gives each warning and error about the
    // file to `sink`. On failure, nothing changes. Gives
    // Error::invalid_argument when the path is loaded already or there is
    // no file interface, Error::file_read when the host cannot give the
    // file, Error::invalid_file when the file has an error, and
    // Error::out_of_memory.
    [[nodiscard]] std::expected<void, Error> load(std::string_view path,
                                                  const DiagnosticSink& sink) noexcept;

    // The index of the loaded event file at `path`, or no_file.
    [[nodiscard]] std::uint32_t find_file(std::string_view path) const noexcept;
    [[nodiscard]] std::uint32_t file_count() const noexcept {
        return static_cast<std::uint32_t>(files_.size());
    }
    // The path of the event file with the index `file`.
    [[nodiscard]] std::string_view file_path(std::uint32_t file) const noexcept {
        return files_[file].view();
    }

    // Loads the event file with the index `file` again, in place of its events
    // and its music. They keep their ids by their names. The errors are those
    // of load(), and on failure, nothing changes.
    [[nodiscard]] std::expected<void, Error> reload(std::uint32_t file,
                                                    const DiagnosticSink& sink) noexcept;

    // Reads the loaded sounds of the sound file at `path` again: the next
    // plays use the new samples, and the old sound stays for the instances
    // that use it, until release_unused_sounds(). A path that no loaded
    // sound has does nothing. When the host cannot give the file or it is
    // broken, gives a warning to `sink`, keeps the old sound and gives
    // Error::file_read or Error::invalid_file.
    [[nodiscard]] std::expected<void, Error> reload_sound(std::string_view path,
                                                          const DiagnosticSink& sink) noexcept;
    // True when the event file with the index `file` names the sound file at
    // `path`, which could not load.
    [[nodiscard]] bool misses_sound(std::uint32_t file, std::string_view path) const noexcept;

    // The sound of the file at `path` for a play by its path, which repeats it
    // when `loop` is true. The sound that another one of these plays uses, or a
    // new one from the host interfaces. release_unused_sounds() releases it
    // when no instance uses it. Gives a warning or an error about the file to
    // `sink`. Gives Error::invalid_argument when the host has no interface for
    // `mode`, Error::file_read when it cannot give the file,
    // Error::invalid_file for a file with no known audio, and
    // Error::out_of_memory.
    [[nodiscard]] std::expected<const Sound*, Error>
    find_or_load_file(std::string_view path, data::LoadMode mode, bool loop,
                      const DiagnosticSink& sink) noexcept;

    // Whether an event or a piece of music that is not removed has the
    // parameter `param` (an index in param_names()), and whether such an event
    // has the value with the number `value` of it.
    [[nodiscard]] bool has_param(std::uint32_t param) const noexcept;
    [[nodiscard]] bool has_param_value(std::uint32_t param, std::uint32_t value) const noexcept;

    // Releases the sounds that no event file names any more, and the ones of
    // files by path, for which `in_use(data)` is false.
    template <class InUse> void release_unused_sounds(const InUse& in_use) noexcept {
        const bool released = release_unused(unused_sounds_, in_use);
        if (release_unused(file_sounds_, in_use) || released) {
            release_unused_setups();
        }
        if (has_unused_endings_) {
            has_unused_endings_ = false;
            for (Sound* sound : sounds_.span()) {
                if (has_unused_ending(*sound)) {
                    if (in_use(sound->data)) {
                        has_unused_endings_ = true;
                    } else {
                        release_unused_endings(*sound);
                    }
                }
            }
        }
    }

    // The id of the event with `name`: its index plus 1, so that 0 is never
    // an id. Gives Error::not_found for a name that no event file has (any
    // more).
    [[nodiscard]] std::expected<std::uint32_t, Error> find(std::string_view name) const noexcept;

    // The event with `event_id`, also when it is removed, or
    // Error::invalid_argument for an id that find() never gave.
    [[nodiscard]] std::expected<Event*, Error> event(std::uint32_t event_id) noexcept;

    // The event with `event_id`, an id that find() gave.
    [[nodiscard]] Event& found_event(std::uint32_t event_id) noexcept {
        return events_[event_id - 1];
    }
    [[nodiscard]] const Event& found_event(std::uint32_t event_id) const noexcept {
        return events_[event_id - 1];
    }

    // All events, in load order.
    [[nodiscard]] std::span<Event> events() noexcept { return events_.span(); }

    // The sounds of the variants of `set`, in file order.
    [[nodiscard]] std::span<const Sound* const> variants(const SoundSet& set) const noexcept {
        return lists_.variants.span().subspan(set.first_variant, set.variant_count);
    }

    // The sound set that a play of `event` uses: the set of the start value
    // of its sound set parameter, or `sounds`.
    [[nodiscard]] SoundSet& play_set(Event& event) noexcept;

    [[nodiscard]] std::span<EventParam> params(const Event& event) noexcept {
        return lists_.params.span().subspan(event.first_param, event.param_count);
    }
    [[nodiscard]] std::span<const EventParam> params(const Event& event) const noexcept {
        return lists_.params.span().subspan(event.first_param, event.param_count);
    }
    // The value numbers of the named parameter `param`.
    [[nodiscard]] std::span<const std::uint32_t> values(const EventParam& param) const noexcept {
        return lists_.value_numbers.span().subspan(param.first_value, param.value_count);
    }
    [[nodiscard]] std::span<const EventCurve> curves(const Event& event) const noexcept {
        return lists_.curves.span().subspan(event.first_curve, event.curve_count);
    }
    [[nodiscard]] std::span<const CurvePoint> points(const EventCurve& curve) const noexcept {
        return lists_.points.span().subspan(curve.first_point, curve.point_count);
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
                    .points =
                        lists_.points.span().subspan(spatial.first_point, spatial.point_count),
                },
            .doppler = spatial.doppler,
            .cone = spatial.cone,
        };
    }

    // The names of the parameters of all loaded events.
    [[nodiscard]] const ParamNames& param_names() const noexcept { return param_names_; }

    [[nodiscard]] MusicStore& music() noexcept { return music_; }
    [[nodiscard]] const MusicStore& music() const noexcept { return music_; }

  private:
    // The events and the music of an event file that loads, with lists of
    // their own, so that the store changes only when all of it loaded.
    struct Fresh {
        explicit Fresh(const EventStore& store) noexcept
            : events(store.allocator_, RKAU_MEMORY_TAG_TEMPORARY), lists(store.allocator_),
              music(store.music_) {}

        Array<Event> events;
        EventLists lists;
        MusicStore::Fresh music;
    };
    // What a store had before a load, for undo_load().
    struct LoadMark {
        std::size_t sounds = 0;
        std::size_t setups = 0;
        ParamNames::Mark names;
    };

    void release_texts(Event& event) const noexcept;

    // Destroys the sounds of `sounds` for which `in_use(data)` is false. Gives
    // true when there was one.
    template <class InUse>
    [[nodiscard]] bool release_unused(Array<Sound*>& sounds, const InUse& in_use) noexcept {
        const std::size_t count = sounds.size();
        std::size_t kept = 0;
        for (Sound* sound : sounds.span()) {
            if (in_use(sound->data)) {
                sounds[kept] = sound;
                ++kept;
            } else {
                destroy_sound(sound);
            }
        }
        sounds.truncate(kept);
        return kept < count;
    }
    // Releases the setups that no sound uses. A game can play many files by
    // path, one after the other, and each can have other encoder settings.
    void release_unused_setups() noexcept;

    // Gives an error for each event and each piece of music of `definitions`
    // that another file than the one with the index `file` has, and true when
    // there is one.
    [[nodiscard]] bool report_duplicates(std::uint32_t file,
                                         const data::EventFileDefinition& definitions,
                                         const DiagnosticSink& sink) const noexcept;
    // Puts the events and the music of `definitions` in the store, in place of
    // the ones of the file with the index `file`.
    [[nodiscard]] std::expected<void, Error>
    replace_content(std::uint32_t file, const data::EventFileDefinition& definitions,
                    const DiagnosticSink& sink) noexcept;
    // Makes room for the events of `definitions` in the lists of the store and
    // in `fresh`, and for the sounds of its layers, so that only the music,
    // loads of sounds and copies of names can fail later.
    [[nodiscard]] std::expected<void, Error>
    reserve_for(const data::EventFileDefinition& definitions, Fresh& fresh) noexcept;
    // Makes the events of `definitions` in `fresh`.
    [[nodiscard]] std::expected<void, Error>
    make_events(std::uint32_t file, const data::EventFileDefinition& definitions, Fresh& fresh,
                const DiagnosticSink& sink) noexcept;
    // Makes the music of `definitions` in `fresh`, and loads its sounds.
    [[nodiscard]] std::expected<void, Error> make_music(std::uint32_t file,
                                                        const data::MusicDefinitions& definitions,
                                                        Fresh& fresh,
                                                        const DiagnosticSink& sink) noexcept;
    // Loads the sound of `definition`, a layer of `section`, the last section
    // that has layers in `fresh`, and adds the layer with its curves. A sound that cannot play
    // in the section is left out, with a warning.
    [[nodiscard]] std::expected<void, Error> add_layer(std::uint32_t file, data::LoadMode mode,
                                                       const data::MusicDefinitions& definitions,
                                                       const data::LayerDefinition& definition,
                                                       MusicSection& section, Fresh& fresh,
                                                       const DiagnosticSink& sink) noexcept;
    // Warns about a piece with `sections` that needs more streams than the
    // context has.
    void report_stream_needs(const data::PieceDefinition& piece,
                             std::span<const MusicSection> sections,
                             std::span<const MusicLayer> layers,
                             const DiagnosticSink& sink) const noexcept;
    // Moves the events of `fresh` to the store and makes `next`, the lists of
    // all events after the reload of the file with the index `file`.
    void put_events(std::uint32_t file, const Fresh& fresh, EventLists& next) noexcept;
    // A new event of `definition` with its own copies of its names.
    [[nodiscard]] std::expected<Event, Error>
    make_event(std::uint32_t file, const data::EventDefinition& definition) const noexcept;
    // Adds the parameters, curves, points and sound sets of `definition` to
    // `event` and loads its sounds.
    [[nodiscard]] std::expected<void, Error>
    load_event(const data::EventDefinition& definition,
               const data::EventFileDefinition& definitions, Event& event, Fresh& fresh,
               const DiagnosticSink& sink) noexcept;
    // The index in ParamNames of the name of `param`, a parameter of the file
    // with the index `file`, which is added when it is new. Gives
    // Error::invalid_file, with an error to `sink`, for a name that has the
    // other kind in another event or piece of music.
    [[nodiscard]] std::expected<std::uint32_t, Error>
    add_param_name(const data::ParamDefinition& param, std::uint32_t file, const Fresh& fresh,
                   const DiagnosticSink& sink) noexcept;
    // Adds the parameters and curves of `definition` to `event`. Gives the
    // errors of add_param_name().
    [[nodiscard]] std::expected<void, Error>
    add_params(const data::EventDefinition& definition,
               const data::EventFileDefinition& definitions, Event& event, Fresh& fresh,
               const DiagnosticSink& sink) noexcept;
    // The same for the parameters of `definition`, a piece of music.
    [[nodiscard]] std::expected<void, Error>
    add_music_params(const data::MusicDefinitions& definitions,
                     const data::PieceDefinition& definition, Piece& piece, Fresh& fresh,
                     const DiagnosticSink& sink) noexcept;
    // True when an event or a piece of music of another file than `file`, or
    // one of `fresh`, has the parameter with the index `name` in ParamNames.
    [[nodiscard]] bool is_param_used(std::uint32_t name, std::uint32_t file,
                                     const Fresh& fresh) const noexcept;
    // Loads the variants of `paths` into `set`.
    [[nodiscard]] std::expected<void, Error> load_set(std::uint32_t file, data::LoadMode mode,
                                                      const EventSettings& settings,
                                                      std::span<const data::SoundDefinition> paths,
                                                      SoundSet& set, EventLists& lists,
                                                      const DiagnosticSink& sink) noexcept;
    // Removes the sounds and names that a failed load added, and undoes its
    // reads of older sounds.
    void undo_load(const LoadMark& mark) noexcept;

    // Adds a copy of `event`, whose items are in `from`, to `target`: the same
    // event with items there.
    [[nodiscard]] static Event copy_event(const Event& event, const EventLists& from,
                                          EventLists& target) noexcept;
    // What `event` still is after its file lost it: its name, and what its
    // instances use.
    [[nodiscard]] static Event without_sounds(const Event& event) noexcept;
    // Gives `event`, whose items are in `lists`, what `old`, the same event
    // before the reload, had from the game and from its plays: the values of
    // its parameters, the pick of each sound set that did not change, and the
    // 3D settings when it is no 3D event any more.
    void keep_state(const Event& old, Event& event, EventLists& lists) const noexcept;
    void keep_params(const Event& old, const Event& event, EventLists& lists) const noexcept;
    void keep_picks(const Event& old, Event& event, EventLists& lists) const noexcept;
    void keep_pick(const SoundSet& old, SoundSet& set, const EventLists& lists) const noexcept;
    // Reads the sound at `index` in sounds_ again (reload_sound()).
    [[nodiscard]] std::expected<void, Error> replace_sound(std::size_t index,
                                                           const DiagnosticSink& sink) noexcept;
    // Moves the sounds that no event, no layer and no missing sound names to
    // unused_sounds_, which has room for them.
    void drop_sounds() noexcept;
    // Takes the memory for the ending of the loop of a stream sound, when it
    // can have one and has no memory for this loop.
    [[nodiscard]] std::expected<void, Error> add_ending(Sound& sound,
                                                        const EventSettings& settings) noexcept;
    [[nodiscard]] std::expected<void, Error> add_ending(Sound& sound, const LoopKey& loop,
                                                        std::size_t samples) noexcept;
    // Takes the memory for the places of the MP3 frames of a stream sound that
    // loops, when it has none. Only a play tells the format of its file.
    [[nodiscard]] std::expected<void, Error> add_places(Sound& sound) const noexcept;
    // Marks the endings that an event or a section of music uses.
    void name_endings() noexcept;
    static void name_ending(const Sound& sound, const LoopKey& loop) noexcept;
    [[nodiscard]] static bool has_unused_ending(const Sound& sound) noexcept;
    void release_unused_endings(Sound& sound) const noexcept;
    void release_ending(StreamEnding* ending) const noexcept;

    // The sound of `definition` of the event file at `event_file`. Gives a
    // warning for a sound with a problem, which cannot play.
    [[nodiscard]] std::expected<Sound*, Error>
    find_or_load_sound(std::string_view event_file, data::LoadMode mode,
                       const data::SoundDefinition& definition,
                       const DiagnosticSink& sink) noexcept;
    // The sound of a file by its path with `key`, or null when no play loaded it.
    [[nodiscard]] Sound* find_file_sound(std::string_view key) const noexcept;
    // Loads the sound of a file by its path.
    [[nodiscard]] std::expected<Sound*, Error> load_file_sound(std::string_view key,
                                                               const DiagnosticSink& sink) noexcept;
    // Whether the host can open the stream file at `path`.
    [[nodiscard]] bool can_open_stream(std::string_view path) const noexcept;
    // Reads the sound with `key` (mode and path) into `sound`. A file that
    // the host cannot give or the decoder does not take sets the problem of
    // the sound; only Error::out_of_memory fails.
    [[nodiscard]] std::expected<void, Error> read_sound(std::string_view key,
                                                        Sound& sound) noexcept;
    [[nodiscard]] std::expected<void, Error>
    read_vorbis(std::string_view bytes, data::LoadMode mode, Sound& sound) noexcept;
    [[nodiscard]] std::expected<void, Error> read_mp3(std::string_view bytes, data::LoadMode mode,
                                                      Sound& sound) const noexcept;
    // The setup for the Vorbis file `bytes`: one that fits, or a new one.
    [[nodiscard]] std::expected<const codec::VorbisSetup*, codec::VorbisFailure>
    find_or_make_setup(std::string_view bytes) noexcept;
    // Keeps the IMA ADPCM WAV file `bytes` for the compressed mode in
    // `sound`. False when the file is not an IMA ADPCM file that can play:
    // the decoded mode then reads it.
    [[nodiscard]] static bool read_ima(std::string_view bytes, Sound& sound) noexcept;
    // Reads a file of a decoder plug-in: decodes it in the decoded mode, and
    // keeps its bytes in the compressed mode.
    [[nodiscard]] std::expected<void, Error> read_plugin(DecoderType& type, std::string_view bytes,
                                                         data::LoadMode mode,
                                                         Sound& sound) const noexcept;
    // Decodes the whole file of a decoder plug-in into `sound`.
    [[nodiscard]] std::expected<void, Error> decode_plugin(const DecoderType& type,
                                                           const rkau_decoder_info& info,
                                                           std::string_view data,
                                                           Sound& sound) const noexcept;
    // Gives a warning for each kind of problem that the markers of `sound`
    // had, at `position`.
    static void report_marker_problems(const Sound& sound, SourcePosition position,
                                       const DiagnosticSink& sink) noexcept;
    // True when `sound` is a variant of `event`.
    [[nodiscard]] bool uses_sound(const Event& event, const Sound* sound) const noexcept;
    // Gives a warning when the loop points of `sound` in an event with
    // `settings` are bad.
    static void report_loop_problem(const Sound& sound, const EventSettings& settings,
                                    SourcePosition position, const DiagnosticSink& sink) noexcept;
    // Gives a warning for each layer that a section with the changed layer
    // `sound` plays without, and when `sound` is too short for a section. A
    // file of many sections gets each warning once.
    void report_layer_problems(const Sound& sound, const DiagnosticSink& sink) noexcept;
    // Gives the warnings about the sample rates of `layers`, the layers of a
    // section, except for a sound that has one (Sound::reported).
    static void report_layer_rates(std::span<const MusicLayer> layers,
                                   const DiagnosticSink& sink) noexcept;
    static void report_other_layer_rate(const Sound& sound, SourcePosition position,
                                        const DiagnosticSink& sink) noexcept;
    // Gives the warning about `problem` of `sound` (loop_problem_text()).
    static void report_problem_text(const Sound& sound, LoopProblem problem,
                                    SourcePosition position, const DiagnosticSink& sink) noexcept;
    // Tells the problem of `sound`, and `result`: what the library does now.
    static void report_problem(const Sound& sound, Severity severity, SourcePosition position,
                               std::string_view result, const DiagnosticSink& sink) noexcept;
    // Reads the markers of the WAV file `bytes` of `frame_count` frames
    // into `sound`. Only Error::out_of_memory fails.
    [[nodiscard]] std::expected<void, Error>
    read_markers(std::string_view bytes, std::uint64_t frame_count, Sound& sound) const noexcept;
    // Gives the memory and the host file of a sound back, and leaves a
    // failed sound with its key.
    void clear_sound(Sound& sound) const noexcept;
    void destroy_sound(Sound* sound) noexcept;
    // A new sound with the samples of `sound`, at its final address.
    [[nodiscard]] std::expected<Sound*, Error> make_sound(std::string_view key,
                                                          Sound&& sound) noexcept;
    [[nodiscard]] std::expected<Sound*, Error> add_sound(std::string_view key,
                                                         Sound&& sound) noexcept;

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
    // settings.
    Array<codec::VorbisSetup*> setups_;
    Array<Sound*> sounds_;
    // The sounds that a reload replaced or that no event names any more: an
    // instance can still use them.
    Array<Sound*> unused_sounds_;
    // The sounds of the files that play by their path. They are not in sounds_:
    // each one goes when its last instance ends, and the list is never longer
    // than the instances.
    Array<Sound*> file_sounds_;
    // A sound of sounds_ can have an ending that no event uses.
    bool has_unused_endings_ = false;
    // An event never leaves the list, so that its id stays (Event::removed).
    Array<Event> events_;
    Array<OwnedText> files_;
    EventLists lists_;
    MusicStore music_;
    ParamNames param_names_;
    NameIndex<EventName> event_names_;
    NameIndex<SoundPath> sound_paths_;
    // Counts the loads, for Sound::load_number.
    std::uint32_t load_count_ = 0;
};

} // namespace rakit::audio
