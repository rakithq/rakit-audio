#pragma once

#include "codec/wav.hpp"
#include "codec/wav_markers.hpp"
#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/event_settings.hpp"
#include "core/host_allocator.hpp"
#include "core/markers.hpp"
#include "core/name_index.hpp"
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

struct Event {
    // The value of last_variant before the first pick.
    static constexpr std::uint32_t no_variant = 0xFFFFFFFFU;

    OwnedText name;
    EventSettings settings;
    // The variants whose sound file loaded: `variant_count` items of the
    // variant list of the store from `first_variant`. 0 when the event plays
    // no sound.
    std::uint32_t first_variant = 0;
    std::uint32_t variant_count = 0;
    // The state of the pick, on the game thread: the last variant that
    // played, and the next one of a sequence.
    std::uint32_t last_variant = no_variant;
    std::uint32_t next_variant = 0;
    // The bus name from the event file, empty for the master bus, and
    // where the name is in that file.
    OwnedText bus_name;
    SourcePosition bus_position{};
    // The index of the event file in the files of the store.
    std::uint32_t file = 0;
    // The index of the bus in the bus graph, which the context sets from the
    // bus name.
    std::uint32_t bus = 0;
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

    // All events, in load order.
    [[nodiscard]] std::span<Event> events() noexcept { return events_.span(); }

    // The path of the event file of `event`.
    [[nodiscard]] std::string_view file_path(const Event& event) const noexcept {
        return files_[event.file].view();
    }

    // The sounds of the variants of `event`, in file order.
    [[nodiscard]] std::span<const Sound* const> variants(const Event& event) const noexcept {
        return variants_.span().subspan(event.first_variant, event.variant_count);
    }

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
    // Removes the events, variants and sounds that a failed load added, and
    // undoes its reads of older sounds.
    void undo_load(std::span<Event> added, std::size_t variants_before,
                   std::size_t sounds_before) noexcept;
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
    Array<Sound*> sounds_;
    Array<Event> events_;
    // The variants of all events.
    Array<const Sound*> variants_;
    Array<OwnedText> files_;
    NameIndex<EventName> event_names_;
    NameIndex<SoundPath> sound_paths_;
    // Counts the loads, for Sound::load_number.
    std::uint32_t load_count_ = 0;
};

} // namespace rakit::audio
