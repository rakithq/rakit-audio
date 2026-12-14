#include "data/event_reader.hpp"

#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/event_settings.hpp"
#include "data/toml.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>
#include <utility>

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

// Reads `sounds`, a list of paths, and adds each path to `variants` as a
// variant of `event`. An empty path is only a warning, and so is a list with
// no usable path: the event loads and plays no sound, as with a missing
// sound file.
std::expected<void, Error> read_sounds(const TomlValue& sounds, EventDefinition& event,
                                       Array<VariantDefinition>& variants,
                                       Reporter& reporter) noexcept {
    if (sounds.type != TomlType::array) {
        reporter.error(sounds.position,
                       MessageBuilder().append("'sounds' must be a list of paths"));
        return {};
    }
    if (sounds.first_child == nullptr) {
        reporter.warning(sounds.position,
                         MessageBuilder().append("'sounds' has no path; the event plays no sound"));
        return {};
    }
    event.first_variant = static_cast<std::uint32_t>(variants.size());
    for (const TomlValue* item = sounds.first_child; item != nullptr; item = item->next) {
        if (item->type != TomlType::string) {
            reporter.error(item->position,
                           MessageBuilder().append("a sound path must be a string"));
        } else if (item->string.empty()) {
            const bool only = item == sounds.first_child && item->next == nullptr;
            reporter.warning(item->position,
                             MessageBuilder().append(only ? "the sound path is empty; the event "
                                                            "plays no sound"
                                                          : "the sound path is empty; the "
                                                            "variant is left out"));
        } else {
            if (const std::expected<void, Error> added = variants.push_back(
                    VariantDefinition{.path = item->string, .position = item->position});
                !added) {
                return added;
            }
            ++event.variant_count;
        }
    }
    return {};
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

// The value of a TOML integer or float as a double, or no value for another
// type.
bool number_value(const TomlValue& value, double& out) noexcept {
    if (value.type == TomlType::integer) {
        out = static_cast<double>(value.integer);
        return true;
    }
    if (value.type == TomlType::floating) {
        out = value.floating;
        return true;
    }
    return false;
}

// Reads a number or a list [min, max] of two numbers from `lowest` to
// `highest`. A number gives a fixed value: min and max are equal.
void read_range(const TomlValue& value, double lowest, double highest, std::string_view range_text,
                ValueRange& out, Reporter& reporter) noexcept {
    const auto form_error = [&](const TomlValue& item) noexcept {
        reporter.error(item.position, MessageBuilder().append("'").append(value.key).append(
                                          "' must be a number or a list of two numbers"));
    };
    const auto check_limits = [&](const TomlValue& item, double number) noexcept {
        if (std::isnan(number) || number < lowest || number > highest) {
            reporter.error(item.position, MessageBuilder()
                                              .append("'")
                                              .append(value.key)
                                              .append("' must be from ")
                                              .append(range_text));
            return false;
        }
        return true;
    };
    double number = 0.0;
    if (number_value(value, number)) {
        if (check_limits(value, number)) {
            out = ValueRange{.min = number, .max = number};
        }
        return;
    }
    const TomlValue* first = value.first_child;
    const TomlValue* second = first == nullptr ? nullptr : first->next;
    if (value.type != TomlType::array || second == nullptr || second->next != nullptr) {
        form_error(value);
        return;
    }
    double min = 0.0;
    double max = 0.0;
    if (!number_value(*first, min)) {
        form_error(*first);
        return;
    }
    if (!number_value(*second, max)) {
        form_error(*second);
        return;
    }
    if (!check_limits(*first, min) || !check_limits(*second, max)) {
        return;
    }
    if (min > max) {
        reporter.error(value.position, MessageBuilder()
                                           .append("the first value of '")
                                           .append(value.key)
                                           .append("' must not be more than the second"));
        return;
    }
    out = ValueRange{.min = min, .max = max};
}

// Reads a number of seconds, 0 or more.
void read_seconds(const TomlValue& value, double& out, Reporter& reporter) noexcept {
    double number = 0.0;
    if (!number_value(value, number) || !std::isfinite(number) || number < 0.0) {
        reporter.error(value.position, MessageBuilder().append("'").append(value.key).append(
                                           "' must be a number of seconds, 0 or more"));
        return;
    }
    out = number;
}

// Reads a whole number from 0 to `highest`. Gives false on an error.
bool read_whole_number(const TomlValue& value, std::uint32_t highest, std::string_view range_text,
                       std::uint32_t& out, Reporter& reporter) noexcept {
    if (value.type != TomlType::integer || value.integer < 0 ||
        std::cmp_greater(value.integer, highest)) {
        reporter.error(value.position, MessageBuilder()
                                           .append("'")
                                           .append(value.key)
                                           .append("' must be a whole number from ")
                                           .append(range_text));
        return false;
    }
    out = static_cast<std::uint32_t>(value.integer);
    return true;
}

// A name that an event file can give as a value, and its meaning.
template <class T> struct NamedValue {
    std::string_view name;
    T value;
};

// Sets `out` to the value of the string of `value` in `names`. For another
// value, gives an error that lists the names in `names_text`.
template <class T, std::size_t Count>
void read_name(const TomlValue& value, const std::array<NamedValue<T>, Count>& names,
               std::string_view names_text, T& out, Reporter& reporter) noexcept {
    if (value.type == TomlType::string) {
        for (const NamedValue<T>& named : names) {
            if (value.string == named.name) {
                out = named.value;
                return;
            }
        }
    }
    reporter.error(
        value.position,
        MessageBuilder().append("'").append(value.key).append("' must be ").append(names_text));
}

// Reads one key of the settings of an event. Gives false for a key that is
// not a setting.
bool read_setting(const TomlValue& key, EventSettings& settings, Reporter& reporter) noexcept {
    if (key.key == "pick") {
        constexpr std::array<NamedValue<PickMode>, 3> names = {
            NamedValue<PickMode>{.name = "random", .value = PickMode::random},
            NamedValue<PickMode>{.name = "random_no_repeat", .value = PickMode::random_no_repeat},
            NamedValue<PickMode>{.name = "sequence", .value = PickMode::sequence},
        };
        read_name(key, names, "'random', 'random_no_repeat' or 'sequence'", settings.pick,
                  reporter);
    } else if (key.key == "volume_db") {
        read_range(key, min_volume_db, max_volume_db, "-96 to 24", settings.volume_db, reporter);
    } else if (key.key == "pitch_semitones") {
        read_range(key, min_pitch_semitones, max_pitch_semitones, "-24 to 24",
                   settings.pitch_semitones, reporter);
    } else if (key.key == "fade_in") {
        read_seconds(key, settings.fade_in_seconds, reporter);
    } else if (key.key == "fade_out") {
        read_seconds(key, settings.fade_out_seconds, reporter);
    } else if (key.key == "loop") {
        if (key.type != TomlType::boolean) {
            reporter.error(key.position, MessageBuilder().append("'loop' must be true or false"));
        } else {
            settings.loop = key.boolean;
        }
    } else if (key.key == "priority") {
        std::uint32_t priority = 0;
        if (read_whole_number(key, max_priority, "0 to 255", priority, reporter)) {
            settings.priority = static_cast<std::uint8_t>(priority);
        }
    } else if (key.key == "max_instances") {
        read_whole_number(key, max_event_instances, "0 to 65536", settings.max_instances, reporter);
    } else if (key.key == "at_limit") {
        constexpr std::array<NamedValue<LimitBehavior>, 3> names = {
            NamedValue<LimitBehavior>{.name = "skip", .value = LimitBehavior::skip},
            NamedValue<LimitBehavior>{.name = "stop_oldest", .value = LimitBehavior::stop_oldest},
            NamedValue<LimitBehavior>{
                .name = "stop_quietest",
                .value = LimitBehavior::stop_quietest,
            },
        };
        read_name(key, names, "'skip', 'stop_oldest' or 'stop_quietest'", settings.at_limit,
                  reporter);
    } else {
        return false;
    }
    return true;
}

// Reads one [events.NAME] table into `event`.
std::expected<void, Error> read_event(const TomlValue& table, EventDefinition& event,
                                      Array<VariantDefinition>& variants,
                                      Reporter& reporter) noexcept {
    event.name = table.key;
    event.position = table.key_position;
    if (table.key.empty()) {
        reporter.error(table.key_position,
                       MessageBuilder().append("an event name cannot be empty"));
    }
    const TomlValue* sounds = nullptr;
    for (const TomlValue* key = table.first_child; key != nullptr; key = key->next) {
        if (key->key == "sounds") {
            sounds = key;
            if (const std::expected<void, Error> read =
                    read_sounds(*key, event, variants, reporter);
                !read) {
                return read;
            }
        } else if (key->key == "bus") {
            read_bus(*key, reporter);
        } else if (key->key == "load") {
            read_load(*key, event, reporter);
        } else if (!read_setting(*key, event.settings, reporter)) {
            reporter.unknown_key(*key);
        }
    }
    if (sounds == nullptr) {
        reporter.warning(table.key_position, MessageBuilder()
                                                 .append("the event '")
                                                 .append(table.key)
                                                 .append("' has no 'sounds'; it plays no sound"));
    }
    return {};
}

} // namespace

std::expected<void, Error> read_event_file(const TomlValue& root, const DiagnosticSink& sink,
                                           EventFileDefinition& out) noexcept {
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
            EventDefinition event;
            if (const std::expected<void, Error> read =
                    read_event(*table, event, out.variants, reporter);
                !read) {
                return read;
            }
            if (const std::expected<void, Error> added = out.events.push_back(event); !added) {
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
