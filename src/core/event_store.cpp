#include "core/event_store.hpp"

#include "codec/wav.hpp"
#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "data/event_reader.hpp"
#include "data/toml.hpp"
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

// The bytes of a file from the host file interface, released at the end of
// the scope.
class HostFile {
  public:
    explicit HostFile(const rkau_file_interface& files) noexcept : files_(&files) {}
    ~HostFile() {
        // A successful load can give null data for an empty file, and it
        // still needs its release.
        if (loaded_) {
            files_->release(files_->user_data, data_, size_);
        }
    }
    HostFile(const HostFile&) = delete;
    HostFile& operator=(const HostFile&) = delete;
    HostFile(HostFile&&) = delete;
    HostFile& operator=(HostFile&&) = delete;

    // Gives Error::file_read when the host cannot give the file.
    std::expected<void, Error> load(std::string_view path) noexcept {
        const void* data = nullptr;
        std::size_t size = 0;
        if (files_->load(files_->user_data, path.data(), path.size(), &data, &size) != RKAU_OK) {
            return std::unexpected(Error::file_read);
        }
        data_ = data;
        size_ = size;
        loaded_ = true;
        return {};
    }

    [[nodiscard]] std::string_view bytes() const noexcept {
        return {static_cast<const char*>(data_), size_};
    }

  private:
    const rkau_file_interface* files_;
    const void* data_ = nullptr;
    std::size_t size_ = 0;
    bool loaded_ = false;
};

// The length of the folder part of `path`, with its last separator: the
// part that the sound paths of an event file are relative to.
std::size_t folder_length(std::string_view path) noexcept {
    const std::size_t separator = path.find_last_of("/\\");
    return separator == std::string_view::npos ? 0 : separator + 1;
}

} // namespace

EventStore::EventStore(const HostAllocator& allocator) noexcept
    : allocator_(allocator), sounds_(allocator, RKAU_MEMORY_TAG_EVENT),
      events_(allocator, RKAU_MEMORY_TAG_EVENT), variants_(allocator, RKAU_MEMORY_TAG_EVENT),
      files_(allocator, RKAU_MEMORY_TAG_EVENT),
      event_names_(allocator, RKAU_MEMORY_TAG_EVENT, EventName{.events = &events_}),
      sound_paths_(allocator, RKAU_MEMORY_TAG_EVENT, SoundPath{.sounds = &sounds_}) {}

EventStore::~EventStore() {
    for (Sound* sound : sounds_.span()) {
        release_text(sound->path);
        allocator_.destroy(sound, RKAU_MEMORY_TAG_SOUND);
    }
    for (Event& event : events_.span()) {
        release_text(event.name);
    }
    for (OwnedText& file : files_.span()) {
        release_text(file);
    }
}

std::expected<void, Error> EventStore::load(std::string_view path, const rkau_file_interface& files,
                                            const DiagnosticSink& sink) noexcept {
    if (files.load == nullptr) {
        return std::unexpected(Error::invalid_argument);
    }
    ++load_count_;
    for (const OwnedText& file : files_.span()) {
        if (file.view() == path) {
            return std::unexpected(Error::invalid_argument);
        }
    }
    std::expected<data::TomlDocument, data::TomlFailure> document =
        std::unexpected(data::TomlFailure{});
    {
        HostFile file(files);
        if (!file.load(path)) {
            sink.report(Severity::error, SourcePosition{.line = 0, .column = 0},
                        "the host cannot give the file");
            return std::unexpected(Error::file_read);
        }
        document = data::TomlDocument::parse(file.bytes(), allocator_, RKAU_MEMORY_TAG_TEMPORARY);
    }
    if (!document) {
        if (document.error().error == Error::invalid_file) {
            sink.report(Severity::error, document.error().position,
                        document.error().message.view());
        }
        return std::unexpected(document.error().error);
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
    return add_events(path, definitions, files, sink);
}

std::expected<void, Error> EventStore::add_events(std::string_view path,
                                                  const data::EventFileDefinition& definitions,
                                                  const rkau_file_interface& files,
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
    const std::size_t variants_before = variants_.size();
    const std::size_t sounds_before = sounds_.size();
    for (std::size_t index = 0; result && index < events.size(); ++index) {
        const data::EventDefinition& definition = events[index];
        std::expected<OwnedText, Error> name = copy_text(definition.name);
        if (!name) {
            result = std::unexpected(name.error());
            break;
        }
        Event event{
            .name = *name,
            .settings = definition.settings,
            .first_variant = static_cast<std::uint32_t>(variants_.size()),
            .variant_count = 0,
            .last_variant = Event::no_variant,
            .next_variant = 0,
        };
        // A variant whose sound file cannot be used is left out, with a
        // warning, so that the event never plays silence for it.
        for (std::uint32_t variant = 0; result && variant < definition.variant_count; ++variant) {
            const std::expected<const Sound*, Error> found = find_or_load_sound(
                path, definitions.variants[definition.first_variant + variant], files, sink);
            if (!found) {
                result = std::unexpected(found.error());
            } else if (*found != nullptr) {
                variants_.push_back_within_capacity(*found);
                ++event.variant_count;
            }
        }
        if (!result) {
            release_text(*name);
            break;
        }
        added.push_back_within_capacity(event);
    }
    if (!result) {
        undo_load(added.span(), variants_before, sounds_before);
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

void EventStore::undo_load(std::span<Event> added, std::size_t variants_before,
                           std::size_t sounds_before) noexcept {
    // Out of memory: remove all that this load added.
    for (Event& event : added) {
        release_text(event.name);
    }
    variants_.truncate(variants_before);
    for (std::size_t index = sounds_before; index < sounds_.size(); ++index) {
        release_text(sounds_[index]->path);
        allocator_.destroy(sounds_[index], RKAU_MEMORY_TAG_SOUND);
    }
    sounds_.truncate(sounds_before);
    // An older sound that this load read again goes back to a failed sound
    // with no samples, so that the next load asks the host again.
    for (Sound* sound : sounds_.span()) {
        if (sound->load_number == load_count_) {
            Sound failed;
            failed.path = sound->path;
            failed.problem = SoundProblem::unreadable;
            *sound = std::move(failed);
        }
    }
    sound_paths_.keep_first(sounds_before);
}

std::expected<const Sound*, Error>
EventStore::find_or_load_sound(std::string_view event_file, const data::VariantDefinition& variant,
                               const rkau_file_interface& files,
                               const DiagnosticSink& sink) noexcept {
    // The sound path is relative to the folder of the event file.
    const std::string_view folder = event_file.substr(0, folder_length(event_file));
    const std::size_t size = folder.size() + variant.path.size();
    const std::expected<char*, Error> joined =
        allocator_.allocate_array<char>(size, RKAU_MEMORY_TAG_TEMPORARY);
    if (!joined) {
        return std::unexpected(joined.error());
    }
    std::memcpy(*joined, folder.data(), folder.size());
    std::memcpy(*joined + folder.size(), variant.path.data(), variant.path.size());
    const std::string_view path(*joined, size);
    const auto release_joined = [&] noexcept {
        allocator_.deallocate_array(*joined, size, RKAU_MEMORY_TAG_TEMPORARY);
    };

    Sound* sound = nullptr;
    if (const std::uint32_t found = sound_paths_.find(path);
        found != decltype(sound_paths_)::not_found) {
        sound = sounds_[found];
        // A file that failed in an earlier load: the host can have it now.
        // No event and no voice uses a failed sound, so it can change.
        if (sound->problem != SoundProblem::none && sound->load_number != load_count_) {
            std::expected<Sound, Error> read = read_sound(path, files);
            if (!read) {
                release_joined();
                return std::unexpected(read.error());
            }
            read->path = sound->path;
            *sound = std::move(*read);
        }
    } else {
        std::expected<Sound, Error> read = read_sound(path, files);
        const std::expected<Sound*, Error> added =
            read ? add_sound(path, std::move(*read)) : std::unexpected(read.error());
        if (!added) {
            release_joined();
            return std::unexpected(added.error());
        }
        sound = *added;
    }
    release_joined();
    if (sound->problem == SoundProblem::none) {
        return sound;
    }
    MessageBuilder message;
    if (sound->problem == SoundProblem::unreadable) {
        message.append("the host cannot give the sound file '")
            .append(sound->path.view())
            .append("'");
    } else {
        message.append("cannot use the sound file '")
            .append(sound->path.view())
            .append("': ")
            .append(sound->reason);
    }
    sink.report(Severity::warning, variant.position, message.view());
    return nullptr;
}

std::expected<Sound, Error> EventStore::read_sound(std::string_view path,
                                                   const rkau_file_interface& files) noexcept {
    Sound sound;
    sound.load_number = load_count_;
    std::expected<codec::DecodedSound, codec::WavFailure> decoded =
        std::unexpected(codec::WavFailure{});
    {
        HostFile file(files);
        if (!file.load(path)) {
            sound.problem = SoundProblem::unreadable;
            return sound;
        }
        decoded = codec::decode_wav(file.bytes(), allocator_, RKAU_MEMORY_TAG_SOUND);
    }
    if (decoded) {
        sound.decoded = std::move(*decoded);
    } else if (decoded.error().error == Error::invalid_file) {
        sound.problem = SoundProblem::undecodable;
        sound.reason = decoded.error().message;
    } else {
        return std::unexpected(decoded.error().error);
    }
    return sound;
}

std::expected<Sound*, Error> EventStore::add_sound(std::string_view path, Sound&& sound) noexcept {
    std::expected<OwnedText, Error> owned_path = copy_text(path);
    if (!owned_path) {
        return std::unexpected(owned_path.error());
    }
    sound.path = *owned_path;
    const std::expected<Sound*, Error> made =
        allocator_.create<Sound>(RKAU_MEMORY_TAG_SOUND, std::move(sound));
    if (!made) {
        release_text(*owned_path);
        return made;
    }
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
