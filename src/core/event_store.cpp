#include "core/event_store.hpp"

#include "codec/vorbis.hpp"
#include "codec/vorbis_file.hpp"
#include "codec/wav.hpp"
#include "codec/wav_markers.hpp"
#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/host_file.hpp"
#include "core/markers.hpp"
#include "core/parameters.hpp"
#include "core/voice_source.hpp"
#include "data/event_reader.hpp"
#include "data/toml.hpp"
#include "data/toml_file.hpp"
#include "rakit_audio.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <span>
#include <string_view>
#include <utility>

namespace rakit::audio {
namespace {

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
    if (sound.ima.frame_count > 0) {
        data.kind = SourceKind::ima;
        data.ima = sound.ima;
    } else if (!sound.file.empty()) {
        data.kind = SourceKind::vorbis;
        data.vorbis = &sound.vorbis;
    } else if (mode_of_key(sound.key.view()) == data::LoadMode::stream) {
        data.kind = SourceKind::stream;
        data.path = sound.path();
    } else {
        data.kind = SourceKind::decoded;
        data.decoded = &sound.decoded;
    }
    data.markers = sound.marker_points.points();
    sound.data = data;
}

// The length of the folder part of `path`, with its last separator: the
// part that the sound paths of an event file are relative to.
std::size_t folder_length(std::string_view path) noexcept {
    const std::size_t separator = path.find_last_of("/\\");
    return separator == std::string_view::npos ? 0 : separator + 1;
}

} // namespace

EventStore::EventStore(const HostAllocator& allocator, const SoundSettings& settings) noexcept
    : allocator_(allocator), settings_(settings), setups_(allocator, RKAU_MEMORY_TAG_EVENT),
      sounds_(allocator, RKAU_MEMORY_TAG_EVENT), events_(allocator, RKAU_MEMORY_TAG_EVENT),
      variants_(allocator, RKAU_MEMORY_TAG_EVENT), files_(allocator, RKAU_MEMORY_TAG_EVENT),
      params_(allocator, RKAU_MEMORY_TAG_EVENT), value_numbers_(allocator, RKAU_MEMORY_TAG_EVENT),
      curves_(allocator, RKAU_MEMORY_TAG_EVENT), points_(allocator, RKAU_MEMORY_TAG_EVENT),
      sets_(allocator, RKAU_MEMORY_TAG_EVENT), param_names_(allocator),
      event_names_(allocator, RKAU_MEMORY_TAG_EVENT, EventName{.events = &events_}),
      sound_paths_(allocator, RKAU_MEMORY_TAG_EVENT, SoundPath{.sounds = &sounds_}) {}

EventStore::~EventStore() {
    for (Sound* sound : sounds_.span()) {
        destroy_sound(sound);
    }
    for (codec::VorbisSetup* setup : setups_.span()) {
        allocator_.destroy(setup, RKAU_MEMORY_TAG_SOUND);
    }
    for (Event& event : events_.span()) {
        release_text(event.name);
        release_text(event.bus_name);
    }
    for (OwnedText& file : files_.span()) {
        release_text(file);
    }
}

std::expected<void, Error> EventStore::load(std::string_view path,
                                            const DiagnosticSink& sink) noexcept {
    const rkau_file_interface& files = settings_.files;
    if (files.load == nullptr) {
        return std::unexpected(Error::invalid_argument);
    }
    ++load_count_;
    for (const OwnedText& file : files_.span()) {
        if (file.view() == path) {
            return std::unexpected(Error::invalid_argument);
        }
    }
    const std::expected<data::TomlDocument, Error> document =
        data::load_toml_file(path, files, allocator_, sink);
    if (!document) {
        return std::unexpected(document.error());
    }
    data::EventFileDefinition definitions(allocator_, RKAU_MEMORY_TAG_TEMPORARY);
    if (const std::expected<void, Error> read =
            data::read_event_file(document->root(), sink, definitions);
        !read) {
        return read;
    }
    bool duplicate = false;
    for (const data::EventDefinition& definition : definitions.events.span()) {
        if (find(definition.name)) {
            sink.report(Severity::error, definition.position,
                        MessageBuilder()
                            .append("the event '")
                            .append(definition.name)
                            .append("' is in another event file")
                            .view());
            duplicate = true;
        }
    }
    if (duplicate) {
        return std::unexpected(Error::invalid_file);
    }
    return add_events(path, definitions, sink);
}

std::expected<void, Error> EventStore::add_events(std::string_view path,
                                                  const data::EventFileDefinition& definitions,
                                                  const DiagnosticSink& sink) noexcept {
    const std::span<const data::EventDefinition> events = definitions.events.span();
    // Each variant can add one sound.
    const std::size_t variant_count = definitions.variants.size();
    // Room for all new items first, so that the adds at the end cannot fail.
    if (const std::expected<void, Error> reserved = events_.reserve_more(events.size());
        !reserved) {
        return reserved;
    }
    if (const std::expected<void, Error> reserved = variants_.reserve_more(variant_count);
        !reserved) {
        return reserved;
    }
    if (const std::expected<void, Error> reserved = sounds_.reserve_more(variant_count);
        !reserved) {
        return reserved;
    }
    if (const std::expected<void, Error> reserved = files_.reserve_more(1); !reserved) {
        return reserved;
    }
    // A sound set parameter has one set for each of its values.
    const std::size_t value_count = definitions.values.size();
    if (const std::expected<void, Error> reserved = params_.reserve_more(definitions.params.size());
        !reserved) {
        return reserved;
    }
    if (const std::expected<void, Error> reserved = value_numbers_.reserve_more(value_count);
        !reserved) {
        return reserved;
    }
    if (const std::expected<void, Error> reserved = curves_.reserve_more(definitions.curves.size());
        !reserved) {
        return reserved;
    }
    if (const std::expected<void, Error> reserved = points_.reserve_more(definitions.points.size());
        !reserved) {
        return reserved;
    }
    if (const std::expected<void, Error> reserved = sets_.reserve_more(value_count); !reserved) {
        return reserved;
    }
    if (const std::expected<void, Error> reserved =
            param_names_.reserve_more(definitions.params.size(), value_count);
        !reserved) {
        return reserved;
    }
    if (const std::expected<void, Error> reserved =
            event_names_.reserve(events_.size() + events.size(), events_.size());
        !reserved) {
        return reserved;
    }
    if (const std::expected<void, Error> reserved =
            sound_paths_.reserve(sounds_.size() + variant_count, sounds_.size());
        !reserved) {
        return reserved;
    }
    Array<Event> added(allocator_, RKAU_MEMORY_TAG_TEMPORARY);
    std::expected<void, Error> result = added.reserve(events.size());
    std::expected<OwnedText, Error> file = copy_text(path);
    if (!file) {
        result = std::unexpected(file.error());
    }
    const LoadMark mark{
        .variants = variants_.size(),
        .sounds = sounds_.size(),
        .setups = setups_.size(),
        .params = params_.size(),
        .values = value_numbers_.size(),
        .curves = curves_.size(),
        .points = points_.size(),
        .sets = sets_.size(),
        .names = param_names_.mark(),
    };
    for (std::size_t index = 0; result && index < events.size(); ++index) {
        std::expected<Event, Error> event = make_event(events[index]);
        if (!event) {
            result = std::unexpected(event.error());
            break;
        }
        result = load_event(path, events[index], definitions, *event, sink);
        if (!result) {
            release_text(event->name);
            release_text(event->bus_name);
            break;
        }
        added.push_back_within_capacity(*event);
    }
    if (!result) {
        undo_load(added.span(), mark);
        if (file) {
            release_text(*file);
        }
        return result;
    }
    const std::size_t events_before = events_.size();
    events_.append_within_capacity(added.span());
    for (std::size_t position = events_before; position < events_.size(); ++position) {
        event_names_.insert(static_cast<std::uint32_t>(position));
    }
    files_.push_back_within_capacity(*file);
    return {};
}

std::expected<Event, Error>
EventStore::make_event(const data::EventDefinition& definition) const noexcept {
    std::expected<OwnedText, Error> name = copy_text(definition.name);
    if (!name) {
        return std::unexpected(name.error());
    }
    std::expected<OwnedText, Error> bus_name = copy_text(definition.bus);
    if (!bus_name) {
        release_text(*name);
        return std::unexpected(bus_name.error());
    }
    return Event{
        .name = *name,
        .settings = definition.settings,
        .sounds = SoundSet(),
        .bus_name = *bus_name,
        .bus_position = definition.bus_position,
        .file = static_cast<std::uint32_t>(files_.size()),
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

std::expected<void, Error> EventStore::load_event(std::string_view path,
                                                  const data::EventDefinition& definition,
                                                  const data::EventFileDefinition& definitions,
                                                  Event& event,
                                                  const DiagnosticSink& sink) noexcept {
    if (const std::expected<void, Error> added = add_params(definition, definitions, event, sink);
        !added) {
        return added;
    }
    // A variant whose sound file cannot be used is left out, with a
    // warning, so that the event never plays silence for it.
    if (const std::expected<void, Error> loaded = load_set(
            path, definition.load,
            definitions.variants.span().subspan(definition.first_variant, definition.variant_count),
            event.sounds, sink);
        !loaded) {
        return loaded;
    }
    for (std::uint32_t set = 0; set < definition.set_count; ++set) {
        const data::SoundSetDefinition& set_definition =
            definitions.sets[definition.first_set + set];
        if (const std::expected<void, Error> loaded =
                load_set(path, definition.load,
                         definitions.variants.span().subspan(set_definition.first_variant,
                                                             set_definition.variant_count),
                         sets_[event.first_set + set_definition.value], sink);
            !loaded) {
            return loaded;
        }
    }
    return {};
}

std::expected<void, Error> EventStore::add_params(const data::EventDefinition& definition,
                                                  const data::EventFileDefinition& definitions,
                                                  Event& event,
                                                  const DiagnosticSink& sink) noexcept {
    event.first_param = static_cast<std::uint32_t>(params_.size());
    for (std::uint32_t index = 0; index < definition.param_count; ++index) {
        const data::ParamDefinition& param = definitions.params[definition.first_param + index];
        const std::expected<std::uint32_t, Error> name = param_names_.add(param.name, param.kind);
        if (!name) {
            if (name.error() == Error::invalid_file) {
                sink.report(Severity::error, param.position,
                            MessageBuilder()
                                .append("the parameter '")
                                .append(param.name)
                                .append(param.kind == ParamKind::number
                                            ? "' has values in another event"
                                            : "' has a range in another event")
                                .append("; one parameter name has one kind in all events")
                                .view());
            }
            return std::unexpected(name.error());
        }
        EventParam added{
            .name_index = *name,
            .kind = param.kind,
            .min = param.min,
            .max = param.max,
            .smoothing_seconds = param.smoothing_seconds,
            .start_value = param.default_value,
            .first_value = static_cast<std::uint32_t>(value_numbers_.size()),
            .value_count = 0,
        };
        for (std::uint32_t value = 0; value < param.value_count; ++value) {
            const std::expected<std::uint32_t, Error> number =
                param_names_.add_value(*name, definitions.values[param.first_value + value].name);
            if (!number) {
                return std::unexpected(number.error());
            }
            value_numbers_.push_back_within_capacity(*number);
            ++added.value_count;
        }
        params_.push_back_within_capacity(added);
        ++event.param_count;
    }
    event.first_curve = static_cast<std::uint32_t>(curves_.size());
    for (std::uint32_t index = 0; index < definition.curve_count; ++index) {
        const data::CurveDefinition& curve = definitions.curves[definition.first_curve + index];
        curves_.push_back_within_capacity(EventCurve{
            .param = curve.param,
            .target = curve.target,
            .first_point = static_cast<std::uint32_t>(points_.size()),
            .point_count = curve.point_count,
        });
        points_.append_within_capacity(
            definitions.points.span().subspan(curve.first_point, curve.point_count));
        ++event.curve_count;
    }
    event.spatial.first_point = static_cast<std::uint32_t>(points_.size());
    points_.append_within_capacity(definitions.points.span().subspan(
        definition.spatial.first_point, definition.spatial.point_count));
    if (definition.set_count > 0) {
        event.set_param = definition.set_param;
        event.first_set = static_cast<std::uint32_t>(sets_.size());
        const std::uint32_t value_count = params_[event.first_param + event.set_param].value_count;
        for (std::uint32_t value = 0; value < value_count; ++value) {
            sets_.push_back_within_capacity(SoundSet());
        }
    }
    return {};
}

std::expected<void, Error> EventStore::load_set(std::string_view path, data::LoadMode mode,
                                                std::span<const data::VariantDefinition> paths,
                                                SoundSet& set,
                                                const DiagnosticSink& sink) noexcept {
    set.first_variant = static_cast<std::uint32_t>(variants_.size());
    for (const data::VariantDefinition& variant : paths) {
        const std::expected<const Sound*, Error> found =
            find_or_load_sound(path, mode, variant, sink);
        if (!found) {
            return std::unexpected(found.error());
        }
        if (*found != nullptr) {
            variants_.push_back_within_capacity(*found);
            ++set.variant_count;
        }
    }
    return {};
}

SoundSet& EventStore::play_set(Event& event) noexcept {
    if (event.set_param == Event::no_param) {
        return event.sounds;
    }
    const auto value =
        static_cast<std::uint32_t>(params_[event.first_param + event.set_param].start_value);
    SoundSet& set = sets_[event.first_set + value];
    return set.variant_count > 0 ? set : event.sounds;
}

void EventStore::undo_load(std::span<Event> added, const LoadMark& mark) noexcept {
    const std::size_t variants_before = mark.variants;
    const std::size_t sounds_before = mark.sounds;
    params_.truncate(mark.params);
    value_numbers_.truncate(mark.values);
    curves_.truncate(mark.curves);
    points_.truncate(mark.points);
    sets_.truncate(mark.sets);
    param_names_.undo(mark.names);
    // Out of memory: remove all that this load added.
    for (Event& event : added) {
        release_text(event.name);
        release_text(event.bus_name);
    }
    variants_.truncate(variants_before);
    for (std::size_t index = sounds_before; index < sounds_.size(); ++index) {
        destroy_sound(sounds_[index]);
    }
    sounds_.truncate(sounds_before);
    // An older sound that this load read again goes back to a failed sound
    // with no samples, so that the next load asks the host again.
    for (Sound* sound : sounds_.span()) {
        if (sound->load_number == load_count_) {
            clear_sound(*sound);
        }
    }
    sound_paths_.keep_first(sounds_before);
    // The sounds that used the new setups are gone.
    for (std::size_t index = mark.setups; index < setups_.size(); ++index) {
        allocator_.destroy(setups_[index], RKAU_MEMORY_TAG_SOUND);
    }
    setups_.truncate(mark.setups);
}

std::expected<const Sound*, Error>
EventStore::find_or_load_sound(std::string_view event_file, data::LoadMode mode,
                               const data::VariantDefinition& variant,
                               const DiagnosticSink& sink) noexcept {
    if (mode == data::LoadMode::stream && !settings_.streams->available()) {
        sink.report(Severity::warning, variant.position,
                    "the load mode 'stream' needs a stream interface; the sound loads with "
                    "the mode 'compressed'");
        mode = data::LoadMode::compressed;
    }
    // The key is the mode, then the sound path relative to the folder of
    // the event file.
    const std::string_view folder = event_file.substr(0, folder_length(event_file));
    const std::size_t size = 1 + folder.size() + variant.path.size();
    const std::expected<char*, Error> joined =
        allocator_.allocate_array<char>(size, RKAU_MEMORY_TAG_TEMPORARY);
    if (!joined) {
        return std::unexpected(joined.error());
    }
    (*joined)[0] = mode_key(mode);
    std::memcpy(*joined + 1, folder.data(), folder.size());
    std::memcpy(*joined + 1 + folder.size(), variant.path.data(), variant.path.size());
    const std::string_view key(*joined, size);
    const auto release_joined = [&] noexcept {
        allocator_.deallocate_array(*joined, size, RKAU_MEMORY_TAG_TEMPORARY);
    };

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
                release_joined();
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
            release_joined();
            return std::unexpected(added.error());
        }
        sound = *added;
    }
    release_joined();
    if (sound->problem == SoundProblem::none) {
        report_marker_problems(*sound, variant, sink);
        return sound;
    }
    MessageBuilder message;
    if (sound->problem == SoundProblem::unreadable) {
        message.append("the host cannot give the sound file '").append(sound->path()).append("'");
    } else {
        message.append("cannot use the sound file '")
            .append(sound->path())
            .append("': ")
            .append(sound->reason);
    }
    sink.report(Severity::warning, variant.position, message.view());
    return nullptr;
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
        void* stream = nullptr;
        std::uint64_t file_size = 0;
        if (settings_.streams->open(path, &stream, &file_size) != RKAU_OK) {
            sound.problem = SoundProblem::unreadable;
            return {};
        }
        settings_.streams->close(stream);
        return {};
    }
    HostFile file(settings_.files);
    if (!file.load(path)) {
        sound.problem = SoundProblem::unreadable;
        return {};
    }
    if (codec::is_ogg(file.bytes())) {
        const std::expected<void, Error> read = read_vorbis(file.bytes(), mode, sound);
        if (read && !sound.file.empty()) {
            // The compressed mode keeps the bytes of the host.
            file.keep();
        }
        return read;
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

void EventStore::report_marker_problems(const Sound& sound, const data::VariantDefinition& variant,
                                        const DiagnosticSink& sink) noexcept {
    codec::for_each_marker_problem(sound.markers.problems(), [&](std::string_view text) noexcept {
        MessageBuilder message;
        message.append("the sound file '").append(sound.path()).append("' has ").append(text);
        sink.report(Severity::warning, variant.position, message.view());
    });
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
        std::expected<codec::VorbisFile, codec::VorbisFailure> file =
            std::unexpected(codec::VorbisFailure{});
        if (const std::expected<const codec::VorbisSetup*, codec::VorbisFailure> setup =
                find_or_make_setup(bytes);
            setup) {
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
    Sound failed;
    failed.key = sound.key;
    failed.problem = SoundProblem::unreadable;
    sound = std::move(failed);
    link_data(sound);
}

void EventStore::destroy_sound(Sound* sound) noexcept {
    clear_sound(*sound);
    release_text(sound->key);
    allocator_.destroy(sound, RKAU_MEMORY_TAG_SOUND);
}

std::expected<Sound*, Error> EventStore::add_sound(std::string_view key, Sound&& sound) noexcept {
    std::expected<OwnedText, Error> owned_key = copy_text(key);
    if (!owned_key) {
        return std::unexpected(owned_key.error());
    }
    const std::expected<Sound*, Error> made =
        allocator_.create<Sound>(RKAU_MEMORY_TAG_SOUND, std::move(sound));
    if (!made) {
        release_text(*owned_key);
        return made;
    }
    (*made)->key = *owned_key;
    link_data(**made);
    sounds_.push_back_within_capacity(*made);
    sound_paths_.insert(static_cast<std::uint32_t>(sounds_.size() - 1));
    return made;
}

std::expected<std::uint32_t, Error> EventStore::find(std::string_view name) const noexcept {
    const std::uint32_t found = event_names_.find(name);
    if (found == decltype(event_names_)::not_found) {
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

std::expected<OwnedText, Error> EventStore::copy_text(std::string_view text) const noexcept {
    if (text.empty()) {
        return OwnedText{};
    }
    const std::expected<char*, Error> memory =
        allocator_.allocate_array<char>(text.size(), RKAU_MEMORY_TAG_EVENT);
    if (!memory) {
        return std::unexpected(memory.error());
    }
    std::memcpy(*memory, text.data(), text.size());
    return OwnedText{.data = *memory, .size = text.size()};
}

void EventStore::release_text(OwnedText& text) const noexcept {
    if (text.data != nullptr) {
        allocator_.deallocate_array(text.data, text.size, RKAU_MEMORY_TAG_EVENT);
        text = OwnedText{};
    }
}

} // namespace rakit::audio
