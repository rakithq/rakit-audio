#include "core/event_store.hpp"

#include "rkau_build_options.h"

#include "codec/file_loop.hpp"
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
#include "core/host_file.hpp"
#include "core/loop_points.hpp"
#include "core/markers.hpp"
#include "core/music_settings.hpp"
#include "core/music_store.hpp"
#include "core/owned_text.hpp"
#include "core/parameters.hpp"
#include "core/plugins.hpp"
#include "core/stream_ending.hpp"
#include "core/stream_places.hpp"
#include "core/voice_source.hpp"
#include "data/event_reader.hpp"
#include "data/music_reader.hpp"
#include "data/param_reader.hpp"
#include "data/sound_keys.hpp"
#include "data/toml.hpp"
#include "data/toml_file.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

namespace rakit::audio {
namespace {

// The reason of the warning for a decoder plug-in whose voice memory does
// not fit in a decoder slot.
constexpr const char* no_room_for_plugin =
    "the voice memory of its decoder plug-in does not fit in a decoder slot "
    "(decoder_memory_size)";

void release_host_file(const rkau_file_interface& files, std::string_view bytes) noexcept {
    files.release(files.user_data, bytes.data(), bytes.size());
}

// The first character of the key of a sound in each load mode.
char mode_key(data::LoadMode mode) noexcept {
    switch (mode) {
    case data::LoadMode::compressed:
        return 'c';
    case data::LoadMode::decoded:
        return 'd';
    case data::LoadMode::stream:
        return 's';
    }
    return 'c';
}

data::LoadMode mode_of_key(std::string_view key) noexcept {
    switch (key.empty() ? 'c' : key.front()) {
    case 'd':
        return data::LoadMode::decoded;
    case 's':
        return data::LoadMode::stream;
    default:
        return data::LoadMode::compressed;
    }
}

// Sets the data of a play of `sound`, which points into the sound, after
// the sound got its final address or its samples.
void link_data(Sound& sound) noexcept {
    SoundData data;
    if (sound.plugin.type != nullptr) {
        data.kind = SourceKind::plugin;
        data.plugin = &sound.plugin;
    } else if (sound.ima.frame_count > 0) {
        data.kind = SourceKind::ima;
        data.ima = sound.ima;
    } else if (sound.mp3.channel_count() > 0) {
        data.kind = SourceKind::mp3;
        data.mp3 = &sound.mp3;
    } else if (!sound.file.empty()) {
        data.kind = SourceKind::vorbis;
        data.vorbis = &sound.vorbis;
    } else if (mode_of_key(sound.key.view()) == data::LoadMode::stream) {
        data.kind = SourceKind::stream;
    } else {
        data.kind = SourceKind::decoded;
        data.decoded = &sound.decoded;
    }
    data.path = sound.path();
    data.markers = sound.marker_points.points();
    data.loop = sound.loop;
    data.endings = sound.endings;
    data.vorbis_length = &sound.vorbis_length;
    data.places = sound.places;
    sound.data = data;
}

// The error of a call for a sound file that did not load.
Error error_of(SoundProblem problem) noexcept {
    return problem == SoundProblem::unreadable ? Error::file_read : Error::invalid_file;
}

// The key of a sound (Sound::key), in work memory.
class SoundKey {
  public:
    explicit SoundKey(const HostAllocator& allocator) noexcept : allocator_(&allocator) {}
    ~SoundKey() {
        if (data_ != nullptr) {
            allocator_->deallocate_array(data_, size_, RKAU_MEMORY_TAG_TEMPORARY);
        }
    }
    SoundKey(const SoundKey&) = delete;
    SoundKey& operator=(const SoundKey&) = delete;
    SoundKey(SoundKey&&) = delete;
    SoundKey& operator=(SoundKey&&) = delete;

    // Makes the key of the file at `folder` and `path`, once.
    [[nodiscard]] std::expected<void, Error> make(data::LoadMode mode, std::string_view folder,
                                                  std::string_view path) noexcept {
        const std::size_t size = 1 + folder.size() + path.size();
        const std::expected<char*, Error> memory =
            allocator_->allocate_array<char>(size, RKAU_MEMORY_TAG_TEMPORARY);
        if (!memory) {
            return std::unexpected(memory.error());
        }
        data_ = *memory;
        size_ = size;
        data_[0] = mode_key(mode);
        std::ranges::copy(folder, data_ + 1);
        std::ranges::copy(path, data_ + 1 + folder.size());
        return {};
    }
    [[nodiscard]] std::string_view view() const noexcept { return {data_, size_}; }

  private:
    const HostAllocator* allocator_;
    char* data_ = nullptr;
    std::size_t size_ = 0;
};

// The length of the folder part of `path`, with its last separator: the
// part that the sound paths of an event file are relative to.
std::size_t folder_length(std::string_view path) noexcept {
    const std::size_t separator = path.find_last_of("/\\");
    return separator == std::string_view::npos ? 0 : separator + 1;
}

// The index of `number` in `values`, or the size of `values`.
std::uint32_t index_of_value(std::span<const std::uint32_t> values, std::uint32_t number) noexcept {
    return static_cast<std::uint32_t>(std::ranges::find(values, number) - values.begin());
}

// Keeps the bytes of the host in `file` when `sound` uses them after its read,
// as in the compressed mode. Gives the result of the read.
std::expected<void, Error> keep_used(std::expected<void, Error> read, const Sound& sound,
                                     HostFile& file) noexcept {
    if (read && !sound.file.empty()) {
        file.keep();
    }
    return read;
}

} // namespace

EventLists::EventLists(const HostAllocator& allocator) noexcept
    : variants(allocator, RKAU_MEMORY_TAG_EVENT), params(allocator, RKAU_MEMORY_TAG_EVENT),
      value_numbers(allocator, RKAU_MEMORY_TAG_EVENT), curves(allocator, RKAU_MEMORY_TAG_EVENT),
      points(allocator, RKAU_MEMORY_TAG_EVENT), sets(allocator, RKAU_MEMORY_TAG_EVENT),
      missing(allocator, RKAU_MEMORY_TAG_EVENT) {}

std::expected<void, Error> EventLists::reserve_for(const EventLists& first,
                                                   const EventLists& second) noexcept {
    std::expected<void, Error> result;
    const auto reserve = [&](auto& list, std::size_t count) noexcept {
        if (result) {
            result = list.reserve(count);
        }
    };
    reserve(variants, first.variants.size() + second.variants.size());
    reserve(params, first.params.size() + second.params.size());
    reserve(value_numbers, first.value_numbers.size() + second.value_numbers.size());
    reserve(curves, first.curves.size() + second.curves.size());
    reserve(points, first.points.size() + second.points.size());
    reserve(sets, first.sets.size() + second.sets.size());
    reserve(missing, first.missing.size() + second.missing.size());
    return result;
}

void EventLists::swap(EventLists& other) noexcept {
    variants.swap(other.variants);
    params.swap(other.params);
    value_numbers.swap(other.value_numbers);
    curves.swap(other.curves);
    points.swap(other.points);
    sets.swap(other.sets);
    missing.swap(other.missing);
}

EventStore::EventStore(const HostAllocator& allocator, const SoundSettings& settings) noexcept
    : allocator_(allocator), settings_(settings), setups_(allocator, RKAU_MEMORY_TAG_EVENT),
      sounds_(allocator, RKAU_MEMORY_TAG_EVENT), unused_sounds_(allocator, RKAU_MEMORY_TAG_EVENT),
      file_sounds_(allocator, RKAU_MEMORY_TAG_EVENT), events_(allocator, RKAU_MEMORY_TAG_EVENT),
      files_(allocator, RKAU_MEMORY_TAG_EVENT), lists_(allocator), music_(allocator),
      param_names_(allocator),
      event_names_(allocator, RKAU_MEMORY_TAG_EVENT, EventName{.events = &events_}),
      sound_paths_(allocator, RKAU_MEMORY_TAG_EVENT, SoundPath{.sounds = &sounds_}) {}

EventStore::~EventStore() {
    for (Sound* sound : sounds_.span()) {
        destroy_sound(sound);
    }
    for (Sound* sound : unused_sounds_.span()) {
        destroy_sound(sound);
    }
    for (Sound* sound : file_sounds_.span()) {
        destroy_sound(sound);
    }
    for (codec::VorbisSetup* setup : setups_.span()) {
        allocator_.destroy(setup, RKAU_MEMORY_TAG_SOUND);
    }
    for (Event& event : events_.span()) {
        release_texts(event);
    }
    for (OwnedText& file : files_.span()) {
        file.release(allocator_);
    }
}

std::uint32_t EventStore::find_file(std::string_view path) const noexcept {
    for (std::uint32_t file = 0; file < file_count(); ++file) {
        if (file_path(file) == path) {
            return file;
        }
    }
    return no_file;
}

std::expected<void, Error> EventStore::load(std::string_view path,
                                            const DiagnosticSink& sink) noexcept {
    if (settings_.files.load == nullptr || find_file(path) != no_file) {
        return std::unexpected(Error::invalid_argument);
    }
    if (const std::expected<void, Error> reserved = files_.reserve_more(1); !reserved) {
        return reserved;
    }
    const std::expected<OwnedText, Error> text = OwnedText::copy(allocator_, path);
    if (!text) {
        return std::unexpected(text.error());
    }
    // The new file has no events yet, so its first load is a reload too.
    const std::uint32_t file = file_count();
    files_.push_back_within_capacity(*text);
    const std::expected<void, Error> loaded = reload(file, sink);
    if (!loaded) {
        files_[file].release(allocator_);
        files_.truncate(file);
    }
    return loaded;
}

std::expected<void, Error> EventStore::reload(std::uint32_t file,
                                              const DiagnosticSink& sink) noexcept {
    ++load_count_;
    const std::expected<data::TomlDocument, Error> document =
        data::load_toml_file(file_path(file), settings_.files, allocator_, sink);
    if (!document) {
        return std::unexpected(document.error());
    }
    data::EventFileDefinition definitions(allocator_, RKAU_MEMORY_TAG_TEMPORARY);
    if (const std::expected<void, Error> read =
            data::read_event_file(document->root(), sink, definitions);
        !read) {
        return read;
    }
    if (report_duplicates(file, definitions, sink)) {
        return std::unexpected(Error::invalid_file);
    }
    return replace_content(file, definitions, sink);
}

bool EventStore::report_duplicates(std::uint32_t file, const data::EventFileDefinition& definitions,
                                   const DiagnosticSink& sink) const noexcept {
    bool duplicate = false;
    const auto report = [&](SourcePosition position, std::string_view what,
                            std::string_view name) noexcept {
        sink.report(Severity::error, position,
                    MessageBuilder()
                        .append("the ")
                        .append(what)
                        .append(" '")
                        .append(name)
                        .append("' is in another event file")
                        .view());
        duplicate = true;
    };
    for (const data::EventDefinition& definition : definitions.events.span()) {
        const std::uint32_t found = event_names_.find(definition.name);
        if (found != decltype(event_names_)::not_found && !events_[found].removed &&
            events_[found].file != file) {
            report(definition.position, "event", definition.name);
        }
    }
    for (const data::PieceDefinition& definition : definitions.music.pieces.span()) {
        if (music_.has_other_file(definition.name, file)) {
            report(definition.position, "piece of music", definition.name);
        }
    }
    return duplicate;
}

std::expected<void, Error> EventStore::replace_content(std::uint32_t file,
                                                       const data::EventFileDefinition& definitions,
                                                       const DiagnosticSink& sink) noexcept {
    Fresh fresh(*this);
    if (const std::expected<void, Error> reserved = reserve_for(definitions, fresh); !reserved) {
        return reserved;
    }
    const LoadMark mark{
        .sounds = sounds_.size(),
        .setups = setups_.size(),
        .names = param_names_.mark(),
    };
    EventLists next(allocator_);
    std::expected<void, Error> result = make_events(file, definitions, fresh, sink);
    if (result) {
        result = make_music(file, definitions.music, fresh, sink);
    }
    if (result) {
        result = next.reserve_for(lists_, fresh.lists);
    }
    if (!result) {
        for (Event& event : fresh.events.span()) {
            release_texts(event);
        }
        music_.undo(fresh.music);
        undo_load(mark);
        return result;
    }
    // From here on, nothing can fail.
    put_events(file, fresh, next);
    music_.put(file, fresh.music);
    lists_.swap(next);
    drop_sounds();
    name_endings();
    return {};
}

std::expected<void, Error> EventStore::reserve_for(const data::EventFileDefinition& definitions,
                                                   Fresh& fresh) noexcept {
    std::expected<void, Error> result;
    const auto check = [&](const std::expected<void, Error>& reserved) noexcept {
        if (result) {
            result = reserved;
        }
    };
    const std::size_t event_count = definitions.events.size();
    const std::size_t variant_count = definitions.variants.size();
    // Each variant and each layer can add one sound.
    const std::size_t sound_count = variant_count + definitions.music.layers.size();
    // A sound set parameter has one set for each of its values.
    const std::size_t value_count = definitions.values.size();
    check(fresh.events.reserve(event_count));
    check(fresh.lists.variants.reserve(variant_count));
    check(fresh.lists.params.reserve(definitions.params.size()));
    check(fresh.lists.value_numbers.reserve(value_count));
    check(fresh.lists.curves.reserve(definitions.curves.size()));
    check(fresh.lists.points.reserve(definitions.points.size()));
    check(fresh.lists.sets.reserve(value_count));
    check(fresh.lists.missing.reserve(sound_count));
    check(events_.reserve_more(event_count));
    check(event_names_.reserve(events_.size() + event_count, events_.size()));
    check(param_names_.reserve_more(definitions.params.size() + definitions.music.params.size(),
                                    value_count));
    check(sounds_.reserve_more(sound_count));
    check(sound_paths_.reserve(sounds_.size() + sound_count, sounds_.size()));
    // For drop_sounds().
    check(unused_sounds_.reserve_more(sounds_.size() + sound_count));
    return result;
}

std::expected<void, Error> EventStore::make_events(std::uint32_t file,
                                                   const data::EventFileDefinition& definitions,
                                                   Fresh& fresh,
                                                   const DiagnosticSink& sink) noexcept {
    for (const data::EventDefinition& definition : definitions.events.span()) {
        const std::expected<Event, Error> event = make_event(file, definition);
        if (!event) {
            return std::unexpected(event.error());
        }
        // The caller releases the names of the events in the list.
        fresh.events.push_back_within_capacity(*event);
        if (const std::expected<void, Error> loaded = load_event(
                definition, definitions, fresh.events[fresh.events.size() - 1], fresh, sink);
            !loaded) {
            return loaded;
        }
    }
    return {};
}

std::expected<void, Error> EventStore::make_music(std::uint32_t file,
                                                  const data::MusicDefinitions& definitions,
                                                  Fresh& fresh,
                                                  const DiagnosticSink& sink) noexcept {
    if (const std::expected<void, Error> made = music_.make(file, definitions, fresh.music);
        !made) {
        return made;
    }
    std::span<Piece> pieces = fresh.music.pieces.span();
    std::span<MusicSection> sections = fresh.music.sections.span();
    for (const data::PieceDefinition& piece : definitions.pieces.span()) {
        if (const std::expected<void, Error> added =
                add_music_params(definitions, piece, pieces.front(), fresh, sink);
            !added) {
            return added;
        }
        pieces = pieces.subspan(1);
        const std::span<const MusicSection> piece_sections = sections.first(piece.section_count);
        for (const data::SectionDefinition& definition :
             definitions.sections.span().subspan(piece.first_section, piece.section_count)) {
            MusicSection& section = sections.front();
            sections = sections.subspan(1);
            section.first_layer = static_cast<std::uint32_t>(fresh.music.layers.size());
            for (const data::LayerDefinition& layer : definitions.layers.span().subspan(
                     definition.first_layer, definition.layer_count)) {
                if (const std::expected<void, Error> added =
                        add_layer(file, piece.load, definitions, layer, section, fresh, sink);
                    !added) {
                    return added;
                }
            }
        }
        report_stream_needs(piece, piece_sections, fresh.music.layers.span(), sink);
    }
    return {};
}

void EventStore::report_stream_needs(const data::PieceDefinition& piece,
                                     std::span<const MusicSection> sections,
                                     std::span<const MusicLayer> layers,
                                     const DiagnosticSink& sink) const noexcept {
    // The most streams of a section, and the most of another one: a change
    // needs both.
    std::uint32_t most = 0;
    std::uint32_t second = 0;
    for (const MusicSection& section : sections) {
        const auto streams = static_cast<std::uint32_t>(
            std::ranges::count_if(layers.subspan(section.first_layer, section.layer_count),
                                  [](const MusicLayer& layer) noexcept {
                                      return layer.sound->data.kind == SourceKind::stream;
                                  }));
        second = std::max(second, std::min(most, streams));
        most = std::max(most, streams);
    }
    if (most + second <= settings_.max_streams) {
        return;
    }
    MessageBuilder message;
    message.append("the piece of music '").append(piece.name).append("' ");
    if (most > settings_.max_streams) {
        message.append(
            "has a section that needs more streams than the context has: it cannot play");
    } else {
        message.append("needs more streams than the context has for two of its sections: the music "
                       "cannot change between them");
    }
    sink.report(Severity::warning, piece.position, message.view());
}

namespace {

// The parameter of `definition`, whose name has the index `name_index`, with
// no values yet.
EventParam make_param(const data::ParamDefinition& definition, std::uint32_t name_index) noexcept {
    return EventParam{
        .name_index = name_index,
        .kind = definition.kind,
        .min = definition.min,
        .max = definition.max,
        .smoothing_seconds = definition.smoothing_seconds,
        .default_value = definition.default_value,
        .start_value = definition.default_value,
        .set = false,
        .first_value = 0,
        .value_count = 0,
    };
}

// True when `sound` cannot play with `layers`, the layers of its section: the
// first one that is not empty tells the sample rate.
bool has_other_rate(const Sound& sound, std::span<const MusicLayer> layers) noexcept {
    const auto first = std::ranges::find_if(
        layers, [](const MusicLayer& layer) noexcept { return !is_empty(*layer.sound); });
    return !is_empty(sound) && first != layers.end() &&
           length_of(first->sound->data).sample_rate != length_of(sound.data).sample_rate;
}

} // namespace

std::expected<void, Error> EventStore::add_layer(std::uint32_t file, data::LoadMode mode,
                                                 const data::MusicDefinitions& definitions,
                                                 const data::LayerDefinition& definition,
                                                 MusicSection& section, Fresh& fresh,
                                                 const DiagnosticSink& sink) noexcept {
    const SourcePosition position = definition.sound.position;
    const std::expected<Sound*, Error> found =
        find_or_load_sound(file_path(file), mode, definition.sound, sink);
    if (!found) {
        return std::unexpected(found.error());
    }
    Sound* const sound = *found;
    if (sound->problem != SoundProblem::none) {
        fresh.lists.missing.push_back_within_capacity(MissingSound{.sound = sound, .file = file});
        return {};
    }
    if (sound->data.kind != SourceKind::stream) {
        // A stream reads its header when it plays. A layer with another rate
        // stays in the list: it can play after a change of its file.
        const SoundLength length = length_of(sound->data);
        if (has_other_rate(*sound, fresh.music.layers.span().subspan(section.first_layer))) {
            report_other_layer_rate(*sound, position, sink);
        } else if (length.frame_count < section_frames(section.seconds(), length.sample_rate)) {
            report_problem_text(*sound, LoopProblem::shorter_than_section, position, sink);
        }
    } else if (const std::expected<void, Error> added = add_ending(
                   *sound, section.loop_key(), settings_.stream_ring_size / sizeof(float));
               !added) {
        // The frames of its file after the last bar.
        return added;
    } else if (const std::expected<void, Error> placed = add_places(*sound); !placed) {
        return placed;
    }
    MusicLayer layer{
        .sound = sound,
        .volume_db = definition.volume_db,
        .first_curve = definition.first_curve,
        .curve_count = definition.curve_count,
    };
    copy_curves(definitions.curves, definitions.points, layer.first_curve, layer.curve_count,
                fresh.music.curves, fresh.music.points);
    fresh.music.layers.push_back_within_capacity(layer);
    ++section.layer_count;
    return {};
}

void EventStore::put_events(std::uint32_t file, const Fresh& fresh, EventLists& next) noexcept {
    for (const Event& event : fresh.events.span()) {
        if (const std::uint32_t found = event_names_.find(event.name.view());
            found != decltype(event_names_)::not_found) {
            events_[found].load_number = load_count_;
        }
    }
    for (Event& event : events_.span()) {
        if (event.load_number == load_count_) {
            // Its new event takes its place below.
            continue;
        }
        const bool lost = event.file == file && !event.removed;
        event = copy_event(lost ? without_sounds(event) : event, lists_, next);
    }
    for (const MissingSound& missing : lists_.missing.span()) {
        if (missing.file != file) {
            next.missing.push_back_within_capacity(missing);
        }
    }
    for (const Event& event : fresh.events.span()) {
        Event added = copy_event(event, fresh.lists, next);
        if (const std::uint32_t found = event_names_.find(event.name.view());
            found != decltype(event_names_)::not_found) {
            Event& old = events_[found];
            keep_state(old, added, next);
            release_texts(old);
            old = added;
        } else {
            events_.push_back_within_capacity(added);
            event_names_.insert(static_cast<std::uint32_t>(events_.size() - 1));
        }
    }
    next.missing.append_within_capacity(fresh.lists.missing.span());
}

std::expected<Event, Error>
EventStore::make_event(std::uint32_t file, const data::EventDefinition& definition) const noexcept {
    std::expected<OwnedText, Error> name = OwnedText::copy(allocator_, definition.name);
    if (!name) {
        return std::unexpected(name.error());
    }
    const std::expected<OwnedText, Error> bus_name = OwnedText::copy(allocator_, definition.bus);
    if (!bus_name) {
        name->release(allocator_);
        return std::unexpected(bus_name.error());
    }
    return Event{
        .name = *name,
        .removed = false,
        .load_number = load_count_,
        .settings = definition.settings,
        .sounds = SoundSet(),
        .bus_name = *bus_name,
        .bus_position = definition.bus_position,
        .file = file,
        .bus = 0,
        .first_param = 0,
        .param_count = 0,
        .first_curve = 0,
        .curve_count = 0,
        .set_param = Event::no_param,
        .first_set = 0,
        .spatial = definition.spatial,
    };
}

std::expected<void, Error> EventStore::load_event(const data::EventDefinition& definition,
                                                  const data::EventFileDefinition& definitions,
                                                  Event& event, Fresh& fresh,
                                                  const DiagnosticSink& sink) noexcept {
    EventLists& lists = fresh.lists;
    if (const std::expected<void, Error> added =
            add_params(definition, definitions, event, fresh, sink);
        !added) {
        return added;
    }
    // A variant whose sound file cannot be used is left out, with a
    // warning, so that the event never plays silence for it.
    if (const std::expected<void, Error> loaded = load_set(
            event.file, definition.load, definition.settings,
            definitions.variants.span().subspan(definition.first_variant, definition.variant_count),
            event.sounds, lists, sink);
        !loaded) {
        return loaded;
    }
    for (std::uint32_t set = 0; set < definition.set_count; ++set) {
        const data::SoundSetDefinition& set_definition =
            definitions.sets[definition.first_set + set];
        if (const std::expected<void, Error> loaded =
                load_set(event.file, definition.load, definition.settings,
                         definitions.variants.span().subspan(set_definition.first_variant,
                                                             set_definition.variant_count),
                         lists.sets[event.first_set + set_definition.value], lists, sink);
            !loaded) {
            return loaded;
        }
    }
    return {};
}

bool EventStore::is_param_used(std::uint32_t name, std::uint32_t file,
                               const Fresh& fresh) const noexcept {
    const auto has_name = [name](const EventParam& param) noexcept {
        return param.name_index == name;
    };
    return std::ranges::any_of(fresh.lists.params.span(), has_name) ||
           std::ranges::any_of(fresh.music.params.span(), has_name) ||
           std::ranges::any_of(
               events_.span(),
               [&](const Event& event) noexcept {
                   return !event.removed && event.file != file &&
                          std::ranges::any_of(
                              lists_.params.span().subspan(event.first_param, event.param_count),
                              has_name);
               }) ||
           std::ranges::any_of(music_.pieces(), [&](const Piece& piece) noexcept {
               return !piece.removed && piece.file != file &&
                      std::ranges::any_of(music_.params(piece), has_name);
           });
}

std::expected<std::uint32_t, Error>
EventStore::add_param_name(const data::ParamDefinition& param, std::uint32_t file,
                           const Fresh& fresh, const DiagnosticSink& sink) noexcept {
    const std::expected<std::uint32_t, Error> name = param_names_.add(param.name, param.kind);
    if (name || name.error() != Error::invalid_file) {
        return name;
    }
    // The name has the other kind. Only the content of the file before the
    // reload can have it, and then the name can change.
    const std::uint32_t found = param_names_.find(param.name);
    if (!is_param_used(found, file, fresh)) {
        param_names_.change_kind(found, param.kind);
        return found;
    }
    sink.report(Severity::error, param.position,
                MessageBuilder()
                    .append("the parameter '")
                    .append(param.name)
                    .append(param.kind == ParamKind::number
                                ? "' has values in another event"
                                : "' has a range in another event or piece of music")
                    .append("; one parameter name has one kind in all event files")
                    .view());
    return name;
}

std::expected<void, Error> EventStore::add_params(const data::EventDefinition& definition,
                                                  const data::EventFileDefinition& definitions,
                                                  Event& event, Fresh& fresh,
                                                  const DiagnosticSink& sink) noexcept {
    EventLists& lists = fresh.lists;
    event.first_param = static_cast<std::uint32_t>(lists.params.size());
    for (const data::ParamDefinition& param :
         definitions.params.span().subspan(definition.first_param, definition.param_count)) {
        const std::expected<std::uint32_t, Error> name =
            add_param_name(param, event.file, fresh, sink);
        if (!name) {
            return std::unexpected(name.error());
        }
        EventParam added = make_param(param, *name);
        added.first_value = static_cast<std::uint32_t>(lists.value_numbers.size());
        for (const data::ValueDefinition& value :
             definitions.values.span().subspan(param.first_value, param.value_count)) {
            const std::expected<std::uint32_t, Error> number =
                param_names_.add_value(*name, value.name);
            if (!number) {
                return std::unexpected(number.error());
            }
            lists.value_numbers.push_back_within_capacity(*number);
            ++added.value_count;
        }
        lists.params.push_back_within_capacity(added);
        ++event.param_count;
    }
    event.first_curve = definition.first_curve;
    event.curve_count = definition.curve_count;
    copy_curves(definitions.curves, definitions.points, event.first_curve, event.curve_count,
                lists.curves, lists.points);
    copy_items(definitions.points, event.spatial.first_point, event.spatial.point_count,
               lists.points);
    if (definition.set_count > 0) {
        event.set_param = definition.set_param;
        event.first_set = static_cast<std::uint32_t>(lists.sets.size());
        const std::uint32_t value_count =
            lists.params[event.first_param + event.set_param].value_count;
        for (std::uint32_t value = 0; value < value_count; ++value) {
            lists.sets.push_back_within_capacity(SoundSet());
        }
    }
    return {};
}

std::expected<void, Error> EventStore::add_music_params(const data::MusicDefinitions& definitions,
                                                        const data::PieceDefinition& definition,
                                                        Piece& piece, Fresh& fresh,
                                                        const DiagnosticSink& sink) noexcept {
    piece.first_param = static_cast<std::uint32_t>(fresh.music.params.size());
    for (const data::ParamDefinition& param :
         definitions.params.span().subspan(definition.first_param, definition.param_count)) {
        const std::expected<std::uint32_t, Error> name =
            add_param_name(param, piece.file, fresh, sink);
        if (!name) {
            return std::unexpected(name.error());
        }
        fresh.music.params.push_back_within_capacity(make_param(param, *name));
        ++piece.param_count;
    }
    return {};
}

std::expected<void, Error> EventStore::load_set(std::uint32_t file, data::LoadMode mode,
                                                const EventSettings& settings,
                                                std::span<const data::SoundDefinition> paths,
                                                SoundSet& set, EventLists& lists,
                                                const DiagnosticSink& sink) noexcept {
    set.first_variant = static_cast<std::uint32_t>(lists.variants.size());
    for (const data::SoundDefinition& variant : paths) {
        const std::expected<Sound*, Error> found =
            find_or_load_sound(file_path(file), mode, variant, sink);
        if (!found) {
            return std::unexpected(found.error());
        }
        if ((*found)->problem == SoundProblem::none) {
            if (const std::expected<void, Error> added = add_ending(**found, settings); !added) {
                return added;
            }
            if (settings.loop) {
                if (const std::expected<void, Error> added = add_places(**found); !added) {
                    return added;
                }
            }
            report_loop_problem(**found, settings, variant.position, sink);
            lists.variants.push_back_within_capacity(*found);
            ++set.variant_count;
        } else {
            lists.missing.push_back_within_capacity(MissingSound{.sound = *found, .file = file});
        }
    }
    return {};
}

SoundSet& EventStore::play_set(Event& event) noexcept {
    if (event.set_param == Event::no_param) {
        return event.sounds;
    }
    const auto value =
        static_cast<std::uint32_t>(lists_.params[event.first_param + event.set_param].start_value);
    SoundSet& set = lists_.sets[event.first_set + value];
    return set.variant_count > 0 ? set : event.sounds;
}

void EventStore::undo_load(const LoadMark& mark) noexcept {
    param_names_.undo(mark.names);
    for (std::size_t index = mark.sounds; index < sounds_.size(); ++index) {
        destroy_sound(sounds_[index]);
    }
    sounds_.truncate(mark.sounds);
    // An older sound that this load read again goes back to a failed sound
    // with no samples, so that the next load asks the host again.
    for (Sound* sound : sounds_.span()) {
        if (sound->load_number == load_count_) {
            clear_sound(*sound);
        }
    }
    sound_paths_.keep_first(mark.sounds);
    // The sounds that used the new setups are gone.
    for (std::size_t index = mark.setups; index < setups_.size(); ++index) {
        allocator_.destroy(setups_[index], RKAU_MEMORY_TAG_SOUND);
    }
    setups_.truncate(mark.setups);
}

Event EventStore::copy_event(const Event& event, const EventLists& from,
                             EventLists& target) noexcept {
    Event copy = event;
    copy_items(from.variants, copy.sounds.first_variant, copy.sounds.variant_count,
               target.variants);
    copy.first_param = static_cast<std::uint32_t>(target.params.size());
    for (EventParam param : from.params.span().subspan(event.first_param, event.param_count)) {
        copy_items(from.value_numbers, param.first_value, param.value_count, target.value_numbers);
        target.params.push_back_within_capacity(param);
    }
    copy_curves(from.curves, from.points, copy.first_curve, copy.curve_count, target.curves,
                target.points);
    copy_items(from.points, copy.spatial.first_point, copy.spatial.point_count, target.points);
    if (event.set_param != Event::no_param) {
        const std::uint32_t set_count =
            from.params[event.first_param + event.set_param].value_count;
        copy.first_set = static_cast<std::uint32_t>(target.sets.size());
        for (SoundSet set : from.sets.span().subspan(event.first_set, set_count)) {
            copy_items(from.variants, set.first_variant, set.variant_count, target.variants);
            target.sets.push_back_within_capacity(set);
        }
    }
    return copy;
}

Event EventStore::without_sounds(const Event& event) noexcept {
    Event rest = event;
    rest.removed = true;
    rest.sounds = SoundSet();
    // A play of the event must not stop the instances that go on.
    rest.settings.max_instances = 0;
    rest.set_param = Event::no_param;
    rest.first_set = 0;
    return rest;
}

void EventStore::keep_state(const Event& old, Event& event, EventLists& lists) const noexcept {
    keep_params(old, event, lists);
    keep_picks(old, event, lists);
    if (!event.spatial.enabled) {
        event.spatial = old.spatial;
        event.spatial.enabled = false;
        copy_items(lists_.points, event.spatial.first_point, event.spatial.point_count,
                   lists.points);
    }
}

void EventStore::keep_params(const Event& old, const Event& event,
                             EventLists& lists) const noexcept {
    const std::span<const EventParam> old_params =
        lists_.params.span().subspan(old.first_param, old.param_count);
    for (EventParam& param : lists.params.span().subspan(event.first_param, event.param_count)) {
        const auto found = std::ranges::find(old_params, param.name_index, &EventParam::name_index);
        if (found == old_params.end() || !found->set || found->kind != param.kind) {
            continue;
        }
        if (param.kind == ParamKind::number) {
            param.start_value = std::clamp(found->start_value, param.min, param.max);
            param.set = true;
            continue;
        }
        const std::uint32_t number = values(*found)[static_cast<std::uint32_t>(found->start_value)];
        const std::uint32_t value = index_of_value(
            lists.value_numbers.span().subspan(param.first_value, param.value_count), number);
        if (value < param.value_count) {
            param.start_value = value;
            param.set = true;
        }
    }
}

void EventStore::keep_picks(const Event& old, Event& event, EventLists& lists) const noexcept {
    keep_pick(old.sounds, event.sounds, lists);
    if (old.set_param == Event::no_param || event.set_param == Event::no_param) {
        return;
    }
    const EventParam& old_param = lists_.params[old.first_param + old.set_param];
    const EventParam& param = lists.params[event.first_param + event.set_param];
    if (old_param.name_index != param.name_index) {
        return;
    }
    for (std::uint32_t value = 0; value < param.value_count; ++value) {
        const std::uint32_t old_value =
            index_of_value(values(old_param), lists.value_numbers[param.first_value + value]);
        if (old_value < old_param.value_count) {
            keep_pick(lists_.sets[old.first_set + old_value], lists.sets[event.first_set + value],
                      lists);
        }
    }
}

void EventStore::keep_pick(const SoundSet& old, SoundSet& set,
                           const EventLists& lists) const noexcept {
    if (std::ranges::equal(lists_.variants.span().subspan(old.first_variant, old.variant_count),
                           lists.variants.span().subspan(set.first_variant, set.variant_count))) {
        set.last_variant = old.last_variant;
        set.next_variant = old.next_variant;
    }
}

void EventStore::drop_sounds() noexcept {
    for (Sound* sound : sounds_.span()) {
        sound->named = false;
    }
    for (Sound* sound : lists_.variants.span()) {
        sound->named = true;
    }
    for (const MusicLayer& layer : music_.layers()) {
        layer.sound->named = true;
    }
    for (const MissingSound& missing : lists_.missing.span()) {
        missing.sound->named = true;
    }
    std::size_t kept = 0;
    for (Sound* sound : sounds_.span()) {
        if (sound->named) {
            sounds_[kept] = sound;
            ++kept;
        } else {
            unused_sounds_.push_back_within_capacity(sound);
        }
    }
    if (kept < sounds_.size()) {
        sounds_.truncate(kept);
        sound_paths_.keep_first(kept);
    }
}

bool EventStore::misses_sound(std::uint32_t file, std::string_view path) const noexcept {
    return std::ranges::any_of(lists_.missing.span(), [&](const MissingSound& missing) noexcept {
        return missing.file == file && missing.sound->path() == path;
    });
}

bool EventStore::has_param(std::uint32_t param) const noexcept {
    return std::ranges::any_of(events_.span(),
                               [&](const Event& event) noexcept {
                                   return !event.removed &&
                                          std::ranges::contains(params(event), param,
                                                                &EventParam::name_index);
                               }) ||
           std::ranges::any_of(music_.pieces(), [&](const Piece& piece) noexcept {
               return std::ranges::contains(music_.params(piece), param, &EventParam::name_index);
           });
}

bool EventStore::has_param_value(std::uint32_t param, std::uint32_t value) const noexcept {
    return std::ranges::any_of(events_.span(), [&](const Event& event) noexcept {
        return !event.removed &&
               std::ranges::any_of(params(event), [&](const EventParam& item) noexcept {
                   return item.name_index == param && std::ranges::contains(values(item), value);
               });
    });
}

std::expected<void, Error> EventStore::reload_sound(std::string_view path,
                                                    const DiagnosticSink& sink) noexcept {
    // A file can be one sound for each load mode. A failed sound needs its
    // event files again (misses_sound()), and each play of a stream opens
    // its file again: only what it keeps for its loops is from the old file.
    std::expected<void, Error> result;
    for (Sound* sound : file_sounds_.span()) {
        // The instances that play keep the old file.
        sound->outdated = sound->outdated || sound->path() == path;
    }
    for (std::size_t index = 0; index < sounds_.size(); ++index) {
        Sound* const old = sounds_[index];
        if (old->path() == path) {
            // The new file can have the size of the old one.
            old->vorbis_length = VorbisLength();
        }
        if (old->path() != path || old->problem != SoundProblem::none ||
            (old->data.kind == SourceKind::stream && old->endings == nullptr &&
             old->places == nullptr)) {
            continue;
        }
        if (const std::expected<void, Error> replaced = replace_sound(index, sink); !replaced) {
            result = replaced;
        }
    }
    return result;
}

std::expected<void, Error> EventStore::replace_sound(std::size_t index,
                                                     const DiagnosticSink& sink) noexcept {
    Sound* const old = sounds_[index];
    if (const std::expected<void, Error> reserved = unused_sounds_.reserve_more(1); !reserved) {
        return reserved;
    }
    Sound read;
    if (const std::expected<void, Error> result = read_sound(old->key.view(), read); !result) {
        return result;
    }
    const std::expected<Sound*, Error> made = make_sound(old->key.view(), std::move(read));
    if (!made) {
        clear_sound(read);
        return std::unexpected(made.error());
    }
    Sound* const sound = *made;
    if (sound->problem != SoundProblem::none) {
        report_problem(*sound, Severity::warning, SourcePosition(), "; the old sound stays", sink);
        const Error error = error_of(sound->problem);
        destroy_sound(sound);
        return std::unexpected(error);
    }
    for (const StreamEnding* ending = old->endings; ending != nullptr; ending = ending->next) {
        if (const std::expected<void, Error> added =
                add_ending(*sound, ending->loop, ending->samples.size());
            !added) {
            destroy_sound(sound);
            return added;
        }
    }
    if (old->places != nullptr) {
        if (const std::expected<void, Error> added = add_places(*sound); !added) {
            destroy_sound(sound);
            return added;
        }
    }
    report_marker_problems(*sound, SourcePosition(), sink);
    // An event that loops uses the loop points of the new file.
    for (const Event& event : events_.span()) {
        if (!event.removed && uses_sound(event, old)) {
            report_loop_problem(*sound, event.settings, SourcePosition(), sink);
        }
    }
    // The key of the place in the list stays, so its index does too.
    sounds_[index] = sound;
    std::ranges::replace(lists_.variants.span(), old, sound);
    for (MusicLayer& layer : music_.layers()) {
        if (layer.sound == old) {
            layer.sound = sound;
        }
    }
    report_layer_problems(*sound, sink);
    for (MissingSound& missing : lists_.missing.span()) {
        if (missing.sound == old) {
            missing.sound = sound;
        }
    }
    unused_sounds_.push_back_within_capacity(old);
    name_endings();
    return {};
}

std::expected<void, Error> EventStore::add_ending(Sound& sound,
                                                  const EventSettings& settings) noexcept {
    // A loop to the end of the sound has no ending. The points of a sound file
    // are not known before the first play.
    const bool can_have_one =
        settings.loop && (!settings.loop_points || settings.loop_points->end > 0);
    if (sound.data.kind != SourceKind::stream || !can_have_one) {
        return {};
    }
    // One ring, and the frames of the crossfade in stereo. The sample rate is
    // not known here: a crossfade at a higher one takes a part of the ring.
    constexpr double sample_rate = 48000.0;
    const double fade =
        settings.loop_exit == LoopExit::now ? settings.loop_exit_fade_seconds * sample_rate : 0.0;
    return add_ending(sound, LoopKey{.points = settings.loop_points, .section_seconds = 0.0},
                      (settings_.stream_ring_size / sizeof(float)) +
                          (static_cast<std::size_t>(std::ceil(fade)) * 2));
}

std::expected<void, Error> EventStore::add_ending(Sound& sound, const LoopKey& loop,
                                                  std::size_t samples) noexcept {
    if (const StreamEnding* found = find_ending(sound.endings, loop);
        found != nullptr && found->samples.size() >= samples) {
        return {};
    }
    const std::expected<float*, Error> memory =
        allocator_.allocate_array<float>(samples, RKAU_MEMORY_TAG_SOUND);
    if (!memory) {
        return std::unexpected(memory.error());
    }
    const std::expected<StreamEnding*, Error> ending =
        allocator_.create<StreamEnding>(RKAU_MEMORY_TAG_SOUND);
    if (!ending) {
        allocator_.deallocate_array(*memory, samples, RKAU_MEMORY_TAG_SOUND);
        return std::unexpected(ending.error());
    }
    (*ending)->loop = loop;
    (*ending)->samples = std::span(*memory, samples);
    (*ending)->rest_samples = settings_.stream_ring_size / sizeof(float) / 2;
    // The first one for its loop wins, so a larger one replaces another.
    (*ending)->next = sound.endings;
    sound.endings = *ending;
    sound.data.endings = *ending;
    return {};
}

std::expected<void, Error> EventStore::add_places(Sound& sound) const noexcept {
#if RKAU_MP3
    if (sound.data.kind == SourceKind::stream && sound.places == nullptr) {
        const std::expected<StreamPlaces*, Error> places =
            allocator_.create<StreamPlaces>(RKAU_MEMORY_TAG_SOUND);
        if (!places) {
            return std::unexpected(places.error());
        }
        sound.places = *places;
        sound.data.places = *places;
    }
#else
    static_cast<void>(sound);
#endif
    return {};
}

void EventStore::name_endings() noexcept {
    for (const Sound* sound : sounds_.span()) {
        for (StreamEnding* ending = sound->endings; ending != nullptr; ending = ending->next) {
            ending->named = false;
            has_unused_endings_ = true;
        }
    }
    for (const Event& event : events_.span()) {
        if (event.removed || !event.settings.loop) {
            continue;
        }
        for (const Sound* sound : sounds_.span()) {
            if (sound->endings != nullptr && uses_sound(event, sound)) {
                name_ending(*sound, LoopKey{
                                        .points = event.settings.loop_points,
                                        .section_seconds = 0.0,
                                    });
            }
        }
    }
    for (const Piece& piece : music_.pieces()) {
        for (const MusicSection& section : music_.sections(piece)) {
            for (const MusicLayer& layer : music_.layers(section)) {
                name_ending(*layer.sound, section.loop_key());
            }
        }
    }
}

void EventStore::name_ending(const Sound& sound, const LoopKey& loop) noexcept {
    if (StreamEnding* const ending = find_ending(sound.endings, loop); ending != nullptr) {
        ending->named = true;
    }
}

bool EventStore::has_unused_ending(const Sound& sound) noexcept {
    const StreamEnding* ending = sound.endings;
    while (ending != nullptr && ending->named) {
        ending = ending->next;
    }
    return ending != nullptr;
}

void EventStore::release_unused_endings(Sound& sound) const noexcept {
    StreamEnding** place = &sound.endings;
    while (*place != nullptr) {
        StreamEnding* const ending = *place;
        if (ending->named) {
            place = &ending->next;
        } else {
            *place = ending->next;
            release_ending(ending);
        }
    }
    sound.data.endings = sound.endings;
}

void EventStore::release_ending(StreamEnding* ending) const noexcept {
    allocator_.deallocate_array(ending->samples.data(), ending->samples.size(),
                                RKAU_MEMORY_TAG_SOUND);
    allocator_.destroy(ending, RKAU_MEMORY_TAG_SOUND);
}

std::expected<Sound*, Error> EventStore::find_or_load_sound(std::string_view event_file,
                                                            data::LoadMode mode,
                                                            const data::SoundDefinition& definition,
                                                            const DiagnosticSink& sink) noexcept {
    if (mode == data::LoadMode::stream && !settings_.streams->available()) {
        sink.report(Severity::warning, definition.position,
                    "the load mode 'stream' needs a stream interface; the sound loads with "
                    "the mode 'compressed'");
        mode = data::LoadMode::compressed;
    }
    // The sound path is relative to the folder of the event file.
    SoundKey joined(allocator_);
    if (const std::expected<void, Error> made =
            joined.make(mode, event_file.substr(0, folder_length(event_file)), definition.path);
        !made) {
        return std::unexpected(made.error());
    }
    const std::string_view key = joined.view();

    Sound* sound = nullptr;
    if (const std::uint32_t found = sound_paths_.find(key);
        found != decltype(sound_paths_)::not_found) {
        sound = sounds_[found];
        // A file that failed in an earlier load: the host can have it now.
        // No event and no voice uses a failed sound, so it can change.
        if (sound->problem != SoundProblem::none && sound->load_number != load_count_) {
            const std::expected<void, Error> read = read_sound(key, *sound);
            link_data(*sound);
            if (!read) {
                return std::unexpected(read.error());
            }
        }
    } else {
        Sound read;
        std::expected<Sound*, Error> added = std::unexpected(Error::out_of_memory);
        if (const std::expected<void, Error> result = read_sound(key, read); result) {
            added = add_sound(key, std::move(read));
        } else {
            added = std::unexpected(result.error());
        }
        if (!added) {
            clear_sound(read);
            return std::unexpected(added.error());
        }
        sound = *added;
    }
    if (sound->problem == SoundProblem::none) {
        report_marker_problems(*sound, definition.position, sink);
    } else {
        report_problem(*sound, Severity::warning, definition.position, {}, sink);
    }
    return sound;
}

std::expected<const Sound*, Error>
EventStore::find_or_load_file(std::string_view path, data::LoadMode mode, bool loop,
                              const DiagnosticSink& sink) noexcept {
    const bool no_streams = mode == data::LoadMode::stream && !settings_.streams->available();
    if (no_streams) {
        mode = data::LoadMode::compressed;
    }
    if (path.empty() || (mode != data::LoadMode::stream && settings_.files.load == nullptr)) {
        return std::unexpected(Error::invalid_argument);
    }
    if (no_streams) {
        sink.report(Severity::warning, SourcePosition(),
                    "the load mode 'stream' needs a stream interface; the file plays with the "
                    "mode 'compressed'");
    }
    SoundKey key(allocator_);
    if (const std::expected<void, Error> made = key.make(mode, {}, path); !made) {
        return std::unexpected(made.error());
    }
    Sound* sound = find_file_sound(key.view());
    if (sound == nullptr) {
        const std::expected<Sound*, Error> loaded = load_file_sound(key.view(), sink);
        if (!loaded) {
            // A broken Vorbis file can have good setup tables.
            release_unused_setups();
            return loaded;
        }
        sound = *loaded;
    } else if (mode == data::LoadMode::stream && !can_open_stream(path)) {
        // Each play of a stream opens the file again.
        Sound gone;
        gone.key = sound->key;
        gone.problem = SoundProblem::unreadable;
        report_problem(gone, Severity::error, SourcePosition(), {}, sink);
        return std::unexpected(Error::file_read);
    }
    if (loop) {
        EventSettings settings;
        settings.loop = true;
        report_loop_problem(*sound, settings, SourcePosition(), sink);
        if (const std::expected<void, Error> added = add_ending(*sound, settings); !added) {
            return std::unexpected(added.error());
        }
        if (const std::expected<void, Error> added = add_places(*sound); !added) {
            return std::unexpected(added.error());
        }
    }
    return sound;
}

Sound* EventStore::find_file_sound(std::string_view key) const noexcept {
    for (Sound* sound : file_sounds_.span()) {
        if (!sound->outdated && sound->key.view() == key) {
            return sound;
        }
    }
    return nullptr;
}

std::expected<Sound*, Error> EventStore::load_file_sound(std::string_view key,
                                                         const DiagnosticSink& sink) noexcept {
    if (const std::expected<void, Error> reserved = file_sounds_.reserve_more(1); !reserved) {
        return std::unexpected(reserved.error());
    }
    Sound read;
    if (const std::expected<void, Error> result = read_sound(key, read); !result) {
        return std::unexpected(result.error());
    }
    const std::expected<Sound*, Error> made = make_sound(key, std::move(read));
    if (!made) {
        clear_sound(read);
        return made;
    }
    Sound* const sound = *made;
    if (sound->problem != SoundProblem::none) {
        report_problem(*sound, Severity::error, SourcePosition(), {}, sink);
        const Error error = error_of(sound->problem);
        destroy_sound(sound);
        return std::unexpected(error);
    }
    file_sounds_.push_back_within_capacity(sound);
    report_marker_problems(*sound, SourcePosition(), sink);
    return sound;
}

void EventStore::release_unused_setups() noexcept {
    const auto uses = [](const Array<Sound*>& sounds, const codec::VorbisSetup* setup) noexcept {
        return std::ranges::contains(sounds.span(), setup, &Sound::setup);
    };
    std::size_t kept = 0;
    for (codec::VorbisSetup* setup : setups_.span()) {
        if (uses(sounds_, setup) || uses(unused_sounds_, setup) || uses(file_sounds_, setup)) {
            setups_[kept] = setup;
            ++kept;
        } else {
            allocator_.destroy(setup, RKAU_MEMORY_TAG_SOUND);
        }
    }
    setups_.truncate(kept);
}

void EventStore::report_problem(const Sound& sound, Severity severity, SourcePosition position,
                                std::string_view result, const DiagnosticSink& sink) noexcept {
    MessageBuilder message;
    if (sound.problem == SoundProblem::unreadable) {
        message.append("the host cannot give the sound file '").append(sound.path()).append("'");
    } else {
        message.append("cannot use the sound file '")
            .append(sound.path())
            .append("': ")
            .append(sound.reason);
    }
    sink.report(severity, position, message.append(result).view());
}

bool EventStore::can_open_stream(std::string_view path) const noexcept {
    void* stream = nullptr;
    std::uint64_t file_size = 0;
    if (settings_.streams->open(path, &stream, &file_size) != RKAU_OK) {
        return false;
    }
    settings_.streams->close(stream);
    return true;
}

std::expected<void, Error> EventStore::read_sound(std::string_view key, Sound& sound) noexcept {
    clear_sound(sound);
    sound.problem = SoundProblem::none;
    sound.reason = {};
    sound.load_number = load_count_;
    const std::string_view path = key.substr(1);
    const data::LoadMode mode = mode_of_key(key);
    if (mode == data::LoadMode::stream) {
        // Stream reads are asynchronous, so the load only checks that the
        // host can open the file. The first play reads its header.
        if (!can_open_stream(path)) {
            sound.problem = SoundProblem::unreadable;
            return {};
        }
        if (settings_.plugins != nullptr &&
            !settings_.plugins->may_fit(path, settings_.decoder_memory_size)) {
            sound.problem = SoundProblem::undecodable;
            sound.reason = no_room_for_plugin;
        }
        return {};
    }
    HostFile file(settings_.files);
    if (!file.load(path)) {
        sound.problem = SoundProblem::unreadable;
        return {};
    }
    if (DecoderType* type = settings_.plugins == nullptr
                                ? nullptr
                                : settings_.plugins->find_decoder(path, file.bytes());
        type != nullptr) {
        return keep_used(read_plugin(*type, file.bytes(), mode, sound), sound, file);
    }
    sound.loop = codec::read_file_loop(file.bytes());
    if (codec::is_vorbis_file(file.bytes())) {
        return keep_used(read_vorbis(file.bytes(), mode, sound), sound, file);
    }
    if (codec::is_mp3_file(file.bytes())) {
        return keep_used(read_mp3(file.bytes(), mode, sound), sound, file);
    }
    if (mode == data::LoadMode::compressed && read_ima(file.bytes(), sound)) {
        const std::expected<void, Error> markers =
            read_markers(file.bytes(), sound.ima.frame_count, sound);
        if (!markers) {
            // The host file goes back with `file`, not with the sound.
            sound.file = {};
            clear_sound(sound);
            return markers;
        }
        // The compressed mode keeps the bytes of the host.
        file.keep();
        return {};
    }
    std::expected<codec::DecodedSound, codec::WavFailure> decoded =
        codec::decode_wav(file.bytes(), allocator_, RKAU_MEMORY_TAG_SOUND);
    if (decoded) {
        sound.decoded = std::move(*decoded);
        const std::expected<void, Error> markers =
            read_markers(file.bytes(), sound.decoded.frame_count(), sound);
        if (!markers) {
            clear_sound(sound);
        }
        return markers;
    }
    if (decoded.error().error == Error::invalid_file) {
        sound.problem = SoundProblem::undecodable;
        sound.reason = decoded.error().message;
    } else {
        return std::unexpected(decoded.error().error);
    }
    return {};
}

void EventStore::report_marker_problems(const Sound& sound, SourcePosition position,
                                        const DiagnosticSink& sink) noexcept {
    codec::for_each_marker_problem(sound.markers.problems(), [&](std::string_view text) noexcept {
        MessageBuilder message;
        message.append("the sound file '").append(sound.path()).append("' has ").append(text);
        sink.report(Severity::warning, position, message.view());
    });
}

bool EventStore::uses_sound(const Event& event, const Sound* sound) const noexcept {
    const auto has_sound = [this, sound](const SoundSet& set) noexcept {
        return std::ranges::contains(
            lists_.variants.span().subspan(set.first_variant, set.variant_count), sound);
    };
    if (has_sound(event.sounds)) {
        return true;
    }
    return event.set_param != Event::no_param &&
           std::ranges::any_of(lists_.sets.span().subspan(
                                   event.first_set, params(event)[event.set_param].value_count),
                               has_sound);
}

void EventStore::report_loop_problem(const Sound& sound, const EventSettings& settings,
                                     SourcePosition position, const DiagnosticSink& sink) noexcept {
    if (!settings.loop || sound.data.kind == SourceKind::stream) {
        return;
    }
    const SoundLength length = length_of(sound.data);
    const LoopProblem problem =
        resolve_loop(settings.loop_points.value_or(sound.loop), length.frame_count,
                     min_loop_frames_of(sound.data.kind, length.sample_rate))
            .problem;
    if (problem != LoopProblem::none) {
        report_problem_text(sound, problem, position, sink);
    }
}

void EventStore::report_layer_problems(const Sound& sound, const DiagnosticSink& sink) noexcept {
    if (sound.data.kind == SourceKind::stream) {
        return;
    }
    for (Sound* item : sounds_.span()) {
        item->reported = false;
    }
    const SoundLength length = length_of(sound.data);
    bool too_short = false;
    for (const Piece& piece : music_.pieces()) {
        for (const MusicSection& section : music_.sections(piece)) {
            const std::span<const MusicLayer> layers = music_.layers(section);
            if (!std::ranges::contains(layers, &sound, &MusicLayer::sound)) {
                continue;
            }
            // The changed layer can be the one that tells the rate, so another
            // one can be the layer that does not play.
            report_layer_rates(layers, sink);
            too_short = too_short || (!has_other_rate(sound, layers) &&
                                      length.frame_count <
                                          section_frames(section.seconds(), length.sample_rate));
        }
    }
    if (too_short) {
        report_problem_text(sound, LoopProblem::shorter_than_section, SourcePosition(), sink);
    }
}

void EventStore::report_layer_rates(std::span<const MusicLayer> layers,
                                    const DiagnosticSink& sink) noexcept {
    for (const MusicLayer& layer : layers) {
        if (!layer.sound->reported && has_other_rate(*layer.sound, layers)) {
            report_other_layer_rate(*layer.sound, SourcePosition(), sink);
            layer.sound->reported = true;
        }
    }
}

void EventStore::report_other_layer_rate(const Sound& sound, SourcePosition position,
                                         const DiagnosticSink& sink) noexcept {
    MessageBuilder message;
    message.append("the sound file '")
        .append(sound.path())
        .append("' has ")
        .append(other_layer_rate_text);
    sink.report(Severity::warning, position, message.view());
}

void EventStore::report_problem_text(const Sound& sound, LoopProblem problem,
                                     SourcePosition position, const DiagnosticSink& sink) noexcept {
    MessageBuilder message;
    message.append("the sound file '")
        .append(sound.path())
        .append("' has ")
        .append(loop_problem_text(problem));
    sink.report(Severity::warning, position, message.view());
}

std::expected<void, Error> EventStore::read_markers(std::string_view bytes,
                                                    std::uint64_t frame_count,
                                                    Sound& sound) const noexcept {
    std::expected<codec::WavMarkers, Error> markers =
        codec::read_wav_markers(bytes, frame_count, allocator_, RKAU_MEMORY_TAG_SOUND);
    if (!markers) {
        return std::unexpected(markers.error());
    }
    sound.markers = std::move(*markers);
    std::expected<MarkerPoints, Error> points = MarkerPoints::make(sound.markers, allocator_);
    if (!points) {
        return std::unexpected(points.error());
    }
    sound.marker_points = std::move(*points);
    return {};
}

bool EventStore::read_ima(std::string_view bytes, Sound& sound) noexcept {
    const std::expected<codec::WavLayout, codec::WavFailure> layout =
        codec::read_wav_layout(bytes, bytes.size());
    if (!layout || layout->format.code != codec::wav_format_ima_adpcm) {
        return false;
    }
    const std::expected<std::uint64_t, codec::WavFailure> frames =
        codec::check_wav_samples(bytes, *layout);
    if (!frames || *frames == 0) {
        // The decode of the decoded mode gives the warning, or the sound
        // with no frames.
        return false;
    }
    sound.file = bytes;
    sound.ima = ImaSound{
        .format = layout->format,
        .samples = bytes.substr(layout->data_offset, layout->data_size),
        .frame_count = *frames,
    };
    return true;
}

std::expected<void, Error> EventStore::read_plugin(DecoderType& type, std::string_view bytes,
                                                   data::LoadMode mode,
                                                   Sound& sound) const noexcept {
    rkau_decoder_info info{};
    const char* reason = nullptr;
    if (!type.open(bytes, bytes.size(), info)) {
        reason = "its decoder plug-in cannot read it";
    } else if (info.frame_count == 0) {
        reason = "its decoder plug-in gives no frame count, which the decoded and the "
                 "compressed load modes need";
    } else if (type.slot_size() > settings_.plugin_slot_size) {
        reason = no_room_for_plugin;
    }
    if (reason != nullptr) {
        sound.problem = SoundProblem::undecodable;
        sound.reason = reason;
        return {};
    }
    const std::string_view data = bytes.substr(static_cast<std::size_t>(info.data_offset),
                                               static_cast<std::size_t>(info.data_size));
    if (mode == data::LoadMode::decoded) {
        return decode_plugin(type, info, data, sound);
    }
    sound.file = bytes;
    sound.plugin = PluginSound{.type = &type, .info = info, .data = data};
    return {};
}

std::expected<void, Error> EventStore::decode_plugin(const DecoderType& type,
                                                     const rkau_decoder_info& info,
                                                     std::string_view data,
                                                     Sound& sound) const noexcept {
    const std::size_t slot_size = type.slot_size();
    const std::expected<void*, Error> block =
        allocator_.allocate_block(slot_size, decoder_voice_alignment, RKAU_MEMORY_TAG_TEMPORARY);
    if (!block) {
        return std::unexpected(block.error());
    }
    auto* slot = static_cast<std::byte*>(*block);
    auto* frames = reinterpret_cast<float*>(slot + type.voice_size());
    const std::size_t channels = info.channel_count;
    // Decodes the sound from its start, at most its frame count, into `out`
    // when it is not empty. Gives the frames.
    const auto decode = [&](std::span<float> out) noexcept {
        const DecoderType::GameCall call(type);
        std::uint64_t byte = 0;
        std::uint64_t skip = 0;
        type.seek(slot, info, 0, byte, skip);
        std::size_t cursor = static_cast<std::size_t>(std::min<std::uint64_t>(byte, data.size()));
        std::uint64_t written = 0;
        while (written < info.frame_count) {
            std::size_t used = 0;
            const std::uint32_t count = type.decode(slot, info, data.substr(cursor), frames, used);
            if (used > data.size() - cursor || count > max_decoder_frames ||
                (count == 0 && used == 0)) {
                break;
            }
            cursor += used;
            const std::size_t skipped = std::min<std::uint64_t>(skip, count);
            skip -= skipped;
            const auto taken = static_cast<std::size_t>(
                std::min<std::uint64_t>(count - skipped, info.frame_count - written));
            if (!out.empty()) {
                codec::copy_safe_samples(frames + (skipped * channels), taken * channels,
                                         out.data() + (written * channels));
            }
            written += taken;
        }
        return static_cast<std::size_t>(written);
    };
    // The first decode counts the frames, so that a wrong frame count of a
    // broken file asks for no more memory than its audio needs.
    const std::size_t frame_count = decode({});
    float* samples = nullptr;
    if (frame_count > 0) {
        const std::expected<float*, Error> made =
            allocator_.allocate_array<float>(frame_count * channels, RKAU_MEMORY_TAG_SOUND);
        if (!made) {
            allocator_.deallocate_block(slot, slot_size, decoder_voice_alignment,
                                        RKAU_MEMORY_TAG_TEMPORARY);
            return std::unexpected(made.error());
        }
        samples = *made;
        const std::size_t written = decode(std::span(samples, frame_count * channels));
        // A plug-in that decodes less the second time plays silence there.
        std::fill(samples + (written * channels), samples + (frame_count * channels), 0.0F);
    }
    allocator_.deallocate_block(slot, slot_size, decoder_voice_alignment,
                                RKAU_MEMORY_TAG_TEMPORARY);
    sound.decoded = codec::DecodedSound(allocator_, RKAU_MEMORY_TAG_SOUND, samples, frame_count,
                                        info.channel_count, info.sample_rate);
    return {};
}

std::expected<void, Error> EventStore::read_vorbis(std::string_view bytes, data::LoadMode mode,
                                                   Sound& sound) noexcept {
    // Work memory of the same size as one slot of the decoder pool, so that
    // a file that loads also plays.
    const std::size_t units = codec::vorbis_memory_units(settings_.decoder_memory_size);
    const std::expected<codec::VorbisMemoryUnit*, Error> memory =
        allocator_.allocate_array<codec::VorbisMemoryUnit>(units, RKAU_MEMORY_TAG_TEMPORARY);
    if (!memory) {
        return std::unexpected(memory.error());
    }
    const std::span<std::byte> work(reinterpret_cast<std::byte*>(*memory),
                                    units * sizeof(codec::VorbisMemoryUnit));
    std::expected<void, Error> result;
    if (mode == data::LoadMode::decoded) {
        std::expected<codec::DecodedSound, codec::VorbisFailure> decoded =
            codec::decode_vorbis(bytes, work, allocator_, RKAU_MEMORY_TAG_SOUND);
        if (decoded) {
            sound.decoded = std::move(*decoded);
        } else if (decoded.error().error == Error::invalid_file) {
            sound.problem = SoundProblem::undecodable;
            sound.reason = decoded.error().message;
        } else {
            result = std::unexpected(decoded.error().error);
        }
    } else {
        const codec::VorbisSetup* used_setup = nullptr;
        std::expected<codec::VorbisFile, codec::VorbisFailure> file =
            std::unexpected(codec::VorbisFailure{});
        if (const std::expected<const codec::VorbisSetup*, codec::VorbisFailure> setup =
                find_or_make_setup(bytes);
            setup) {
            used_setup = *setup;
            file = codec::VorbisFile::open(bytes, **setup, work, allocator_, RKAU_MEMORY_TAG_SOUND);
        } else {
            file = std::unexpected(setup.error());
        }
        // The setup of a file with such large blocks needs too much memory
        // already. This check keeps a reader in its slot also when the
        // decoder changes.
        if (file && file->reader_memory_size() >
                        codec::vorbis_reader_slot_size(settings_.decoder_memory_size)) {
            file = std::unexpected(codec::VorbisFailure{
                .error = Error::invalid_file,
                .message = codec::vorbis_memory_message,
            });
        }
        if (file) {
            sound.file = bytes;
            sound.vorbis = std::move(*file);
            sound.setup = used_setup;
        } else if (file.error().error == Error::invalid_file) {
            sound.problem = SoundProblem::undecodable;
            sound.reason = file.error().message;
        } else {
            result = std::unexpected(file.error().error);
        }
    }
    allocator_.deallocate_array(*memory, units, RKAU_MEMORY_TAG_TEMPORARY);
    return result;
}

std::expected<void, Error> EventStore::read_mp3(std::string_view bytes, data::LoadMode mode,
                                                Sound& sound) const noexcept {
    codec::Mp3Failure failure;
    if (mode == data::LoadMode::decoded) {
        std::expected<codec::DecodedSound, codec::Mp3Failure> decoded =
            codec::decode_mp3(bytes, allocator_, RKAU_MEMORY_TAG_SOUND);
        if (decoded) {
            sound.decoded = std::move(*decoded);
            return {};
        }
        failure = decoded.error();
    } else if (codec::Mp3Reader::memory_size() >
               codec::vorbis_reader_slot_size(settings_.decoder_memory_size)) {
        failure.message = codec::vorbis_memory_message;
    } else {
        std::expected<codec::Mp3File, codec::Mp3Failure> file =
            codec::Mp3File::open(bytes, allocator_, RKAU_MEMORY_TAG_SOUND);
        if (file) {
            sound.file = bytes;
            sound.mp3 = std::move(*file);
            return {};
        }
        failure = file.error();
    }
    if (failure.error != Error::invalid_file) {
        return std::unexpected(failure.error);
    }
    sound.problem = SoundProblem::undecodable;
    sound.reason = failure.message;
    return {};
}

std::expected<const codec::VorbisSetup*, codec::VorbisFailure>
EventStore::find_or_make_setup(std::string_view bytes) noexcept {
    for (const codec::VorbisSetup* setup : setups_.span()) {
        if (setup->fits(bytes)) {
            return setup;
        }
    }
    std::expected<codec::VorbisSetup, codec::VorbisFailure> made = codec::VorbisSetup::make(
        bytes, settings_.decoder_memory_size, allocator_, RKAU_MEMORY_TAG_SOUND);
    if (!made) {
        return std::unexpected(made.error());
    }
    const auto failure = [](Error error) noexcept {
        return std::unexpected(codec::VorbisFailure{.error = error, .message = {}});
    };
    if (const std::expected<void, Error> reserved = setups_.reserve_more(1); !reserved) {
        return failure(reserved.error());
    }
    const std::expected<codec::VorbisSetup*, Error> setup =
        allocator_.create<codec::VorbisSetup>(RKAU_MEMORY_TAG_SOUND, std::move(*made));
    if (!setup) {
        return failure(setup.error());
    }
    setups_.push_back_within_capacity(*setup);
    return *setup;
}

void EventStore::clear_sound(Sound& sound) const noexcept {
    if (!sound.file.empty()) {
        release_host_file(settings_.files, sound.file);
    }
    while (sound.endings != nullptr) {
        release_ending(std::exchange(sound.endings, sound.endings->next));
    }
    if (sound.places != nullptr) {
        allocator_.destroy(sound.places, RKAU_MEMORY_TAG_SOUND);
    }
    Sound failed;
    failed.key = sound.key;
    failed.problem = SoundProblem::unreadable;
    sound = std::move(failed);
    link_data(sound);
}

void EventStore::destroy_sound(Sound* sound) noexcept {
    clear_sound(*sound);
    sound->key.release(allocator_);
    allocator_.destroy(sound, RKAU_MEMORY_TAG_SOUND);
}

std::expected<Sound*, Error> EventStore::make_sound(std::string_view key, Sound&& sound) noexcept {
    std::expected<OwnedText, Error> owned_key = OwnedText::copy(allocator_, key);
    if (!owned_key) {
        return std::unexpected(owned_key.error());
    }
    const std::expected<Sound*, Error> made =
        allocator_.create<Sound>(RKAU_MEMORY_TAG_SOUND, std::move(sound));
    if (!made) {
        owned_key->release(allocator_);
        return made;
    }
    (*made)->key = *owned_key;
    link_data(**made);
    return made;
}

std::expected<Sound*, Error> EventStore::add_sound(std::string_view key, Sound&& sound) noexcept {
    const std::expected<Sound*, Error> made = make_sound(key, std::move(sound));
    if (made) {
        sounds_.push_back_within_capacity(*made);
        sound_paths_.insert(static_cast<std::uint32_t>(sounds_.size() - 1));
    }
    return made;
}

std::expected<std::uint32_t, Error> EventStore::find(std::string_view name) const noexcept {
    const std::uint32_t found = event_names_.find(name);
    if (found == decltype(event_names_)::not_found || events_[found].removed) {
        return std::unexpected(Error::not_found);
    }
    return found + 1;
}

std::expected<Event*, Error> EventStore::event(std::uint32_t event_id) noexcept {
    if (event_id == 0 || event_id > events_.size()) {
        return std::unexpected(Error::invalid_argument);
    }
    return &events_[event_id - 1];
}

void EventStore::release_texts(Event& event) const noexcept {
    event.name.release(allocator_);
    event.bus_name.release(allocator_);
}

} // namespace rakit::audio
