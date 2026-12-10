#include "data/event_reader.hpp"

#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "data/toml.hpp"

#include <array>
#include <expected>
#include <string_view>

namespace rakit::audio::data {
namespace {

// The bus that all events use until the mix file exists.
constexpr std::string_view master_bus = "master";

// Reports to a sink and remembers whether an error came.
class Reporter {
  public:
    explicit Reporter(const DiagnosticSink& sink) noexcept : sink_(&sink) {}

    void warning(SourcePosition where, const MessageBuilder& message) const noexcept {
        sink_->report(Severity::warning, where, message.view());
    }
    void error(SourcePosition where, const MessageBuilder& message) noexcept {
        sink_->report(Severity::error, where, message.view());
        failed_ = true;
    }
    void unknown_key(const TomlValue& value) const noexcept {
        warning(value.key_position,
                MessageBuilder().append("unknown key '").append(value.key).append("'"));
    }
    [[nodiscard]] bool failed() const noexcept { return failed_; }

  private:
    const DiagnosticSink* sink_;
    bool failed_ = false;
};

// Reads `sounds`, a list of paths, and sets the sound of `event` to the
// first path. A list with no usable path is only a warning: the event loads
// and plays no sound, as with a missing sound file.
void read_sounds(const TomlValue& sounds, EventDefinition& event, Reporter& reporter) noexcept {
    if (sounds.type != TomlType::array) {
        reporter.error(sounds.position,
                       MessageBuilder().append("'sounds' must be a list of paths"));
        return;
    }
    if (sounds.first_child == nullptr) {
        reporter.warning(sounds.position,
                         MessageBuilder().append("'sounds' has no path; the event plays no sound"));
        return;
    }
    for (const TomlValue* item = sounds.first_child; item != nullptr; item = item->next) {
        if (item->type != TomlType::string) {
            reporter.error(item->position,
                           MessageBuilder().append("a sound path must be a string"));
        } else if (item->string.empty()) {
            reporter.warning(item->position,
                             MessageBuilder().append(item == sounds.first_child
                                                         ? "the sound path is empty; the event "
                                                           "plays no sound"
                                                         : "the sound path is empty"));
        } else if (item == sounds.first_child) {
            event.sound = item->string;
            event.sound_position = item->position;
        } else {
            reporter.warning(item->position,
                             MessageBuilder().append("only the first sound plays; this version "
                                                     "has no variants"));
        }
    }
}

void read_bus(const TomlValue& bus, Reporter& reporter) noexcept {
    if (bus.type != TomlType::string) {
        reporter.error(bus.position, MessageBuilder().append("'bus' must be a string"));
    } else if (bus.string != master_bus) {
        reporter.warning(bus.position, MessageBuilder()
                                           .append("unknown bus '")
                                           .append(bus.string)
                                           .append("'; the event plays on the master bus"));
    }
}

void read_load(const TomlValue& load, EventDefinition& event, Reporter& reporter) noexcept {
    struct Mode {
        std::string_view name;
        LoadMode mode;
    };
    constexpr std::array<Mode, 3> modes = {
        Mode{.name = "compressed", .mode = LoadMode::compressed},
        Mode{.name = "decoded", .mode = LoadMode::decoded},
        Mode{.name = "stream", .mode = LoadMode::stream},
    };
    if (load.type == TomlType::string) {
        for (const Mode& mode : modes) {
            if (load.string == mode.name) {
                event.load = mode.mode;
                return;
            }
        }
    }
    reporter.error(load.position, MessageBuilder().append(
                                      R"('load' must be "compressed", "decoded" or "stream")"));
}

void read_loop(const TomlValue& loop, EventDefinition& event, Reporter& reporter) noexcept {
    if (loop.type != TomlType::boolean) {
        reporter.error(loop.position, MessageBuilder().append("'loop' must be true or false"));
        return;
    }
    event.loop = loop.boolean;
}

// Reads one [events.NAME] table.
EventDefinition read_event(const TomlValue& table, Reporter& reporter) noexcept {
    EventDefinition event{
        .name = table.key,
        .position = table.key_position,
        .sound = {},
        .sound_position = {},
        .load = LoadMode::compressed,
        .loop = false,
    };
    if (table.key.empty()) {
        reporter.error(table.key_position,
                       MessageBuilder().append("an event name cannot be empty"));
    }
    const TomlValue* sounds = nullptr;
    for (const TomlValue* key = table.first_child; key != nullptr; key = key->next) {
        if (key->key == "sounds") {
            sounds = key;
            read_sounds(*key, event, reporter);
        } else if (key->key == "bus") {
            read_bus(*key, reporter);
        } else if (key->key == "load") {
            read_load(*key, event, reporter);
        } else if (key->key == "loop") {
            read_loop(*key, event, reporter);
        } else {
            reporter.unknown_key(*key);
        }
    }
    if (sounds == nullptr) {
        reporter.warning(table.key_position, MessageBuilder()
                                                 .append("the event '")
                                                 .append(table.key)
                                                 .append("' has no 'sounds'; it plays no sound"));
    }
    return event;
}

} // namespace

std::expected<void, Error> read_event_file(const TomlValue& root, const DiagnosticSink& sink,
                                           Array<EventDefinition>& out) noexcept {
    Reporter reporter(sink);
    for (const TomlValue* key = root.first_child; key != nullptr; key = key->next) {
        if (key->key != "events") {
            reporter.unknown_key(*key);
            continue;
        }
        if (key->type != TomlType::table) {
            reporter.error(key->position, MessageBuilder().append("'events' must be a table"));
            continue;
        }
        for (const TomlValue* table = key->first_child; table != nullptr; table = table->next) {
            if (table->type != TomlType::table) {
                reporter.error(table->position, MessageBuilder()
                                                    .append("the event '")
                                                    .append(table->key)
                                                    .append("' must be a table"));
                continue;
            }
            const EventDefinition event = read_event(*table, reporter);
            if (const std::expected<void, Error> added = out.push_back(event); !added) {
                return added;
            }
        }
    }
    if (reporter.failed()) {
        return std::unexpected(Error::invalid_file);
    }
    return {};
}

} // namespace rakit::audio::data
