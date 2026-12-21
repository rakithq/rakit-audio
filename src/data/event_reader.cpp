#include "data/event_reader.hpp"

#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/event_settings.hpp"
#include "core/loop_points.hpp"
#include "core/panner.hpp"
#include "core/parameters.hpp"
#include "data/reader_support.hpp"
#include "data/toml.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <span>
#include <string_view>

namespace rakit::audio::data {
namespace {

// Reads a list of paths and adds each path to `variants`: the variants from
// `first` on, `count` of them. For `sounds`, an empty path is only a warning,
// and so is a list with no usable path: the event loads and plays no sound,
// as with a missing sound file. For a sound set (`set_name` not empty), the
// value then plays the `sounds` of the event.
std::expected<void, Error> read_paths(const TomlValue& list, std::string_view set_name,
                                      std::uint32_t& first, std::uint32_t& count,
                                      Array<VariantDefinition>& variants,
                                      Reporter& reporter) noexcept {
    if (list.type != TomlType::array) {
        reporter.error(list.position, MessageBuilder().append("'").append(list.key).append(
                                          "' must be a list of paths"));
        return {};
    }
    if (list.first_child == nullptr) {
        if (set_name.empty()) {
            reporter.warning(list.position, MessageBuilder().append(
                                                "'sounds' has no path; the event plays no sound"));
        } else {
            reporter.warning(list.position, MessageBuilder()
                                                .append("the sound set '")
                                                .append(set_name)
                                                .append("' has no path"));
        }
        return {};
    }
    first = static_cast<std::uint32_t>(variants.size());
    for (const TomlValue* item = list.first_child; item != nullptr; item = item->next) {
        if (item->type != TomlType::string) {
            reporter.error(item->position,
                           MessageBuilder().append("a sound path must be a string"));
        } else if (item->string.empty()) {
            const bool only = set_name.empty() && item == list.first_child && item->next == nullptr;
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
            ++count;
        }
    }
    return {};
}

// Reads the bus name of an event. The context finds the bus when it knows
// the mix.
void read_bus(const TomlValue& bus, EventDefinition& event, Reporter& reporter) noexcept {
    if (bus.type != TomlType::string) {
        reporter.error(bus.position, MessageBuilder().append("'bus' must be a string"));
        return;
    }
    if (bus.string.empty()) {
        // An empty name is in no mix: the event plays on the master bus, as
        // with each name that is not in the mix.
        reporter.warning(bus.position,
                         MessageBuilder().append("the bus name is empty; the event plays on the "
                                                 "master bus"));
        return;
    }
    event.bus = bus.string;
    event.bus_position = bus.position;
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

// A name that an event file can give as a value, and its meaning.
template <class T> struct NamedValue {
    std::string_view name;
    T value;
};

// Sets `out` to the value of the string of `value` in `names`. For another
// value, gives an error that lists the names in `names_text`.
template <class T, std::size_t Count>
bool read_name(const TomlValue& value, const std::array<NamedValue<T>, Count>& names,
               std::string_view names_text, T& out, Reporter& reporter) noexcept {
    if (value.type == TomlType::string) {
        for (const NamedValue<T>& named : names) {
            if (value.string == named.name) {
                out = named.value;
                return true;
            }
        }
    }
    reporter.error(
        value.position,
        MessageBuilder().append("'").append(value.key).append("' must be ").append(names_text));
    return false;
}

// Reads the `range` of a number parameter: a list of two finite numbers,
// the first less than the second.
void read_param_range(const TomlValue& range, ParamDefinition& param, Reporter& reporter) noexcept {
    const TomlValue* first = range.first_child;
    const TomlValue* second = first == nullptr ? nullptr : first->next;
    double min = 0.0;
    double max = 0.0;
    if (range.type != TomlType::array || second == nullptr || second->next != nullptr ||
        !number_value(*first, min) || !number_value(*second, max) || !std::isfinite(min) ||
        !std::isfinite(max)) {
        reporter.error(range.position,
                       MessageBuilder().append("'range' must be a list of two numbers"));
        return;
    }
    if (min >= max) {
        reporter.error(range.position,
                       MessageBuilder().append("the first value of 'range' must be less than the "
                                               "second"));
        return;
    }
    // The game sets values as floats, and the width of the range must be a
    // finite double.
    constexpr auto largest = static_cast<double>(std::numeric_limits<float>::max());
    if (min < -largest || max > largest) {
        reporter.error(
            range.position,
            MessageBuilder().append("the values of 'range' must fit in a float (at most 3.4e38)"));
        return;
    }
    param.min = min;
    param.max = max;
}

// Reads the `values` of a named parameter: a list of different names, not
// empty, at most max_param_values.
std::expected<void, Error> read_param_values(const TomlValue& list, ParamDefinition& param,
                                             Array<ValueDefinition>& values,
                                             Reporter& reporter) noexcept {
    if (list.type != TomlType::array || list.first_child == nullptr) {
        reporter.error(list.position,
                       MessageBuilder().append("'values' must be a list of one or more names"));
        return {};
    }
    param.first_value = static_cast<std::uint32_t>(values.size());
    for (const TomlValue* item = list.first_child; item != nullptr; item = item->next) {
        if (param.value_count == max_param_values) {
            reporter.error(list.position,
                           MessageBuilder().append("a parameter can have at most 32 values"));
            return {};
        }
        if (item->type != TomlType::string) {
            reporter.error(item->position, MessageBuilder().append("a value name must be text"));
            continue;
        }
        if (item->string.empty()) {
            reporter.error(item->position, MessageBuilder().append("a value name cannot be empty"));
            continue;
        }
        bool repeated = false;
        for (std::uint32_t index = 0; index < param.value_count; ++index) {
            repeated = repeated || values[param.first_value + index].name == item->string;
        }
        if (repeated) {
            reporter.error(item->position, MessageBuilder()
                                               .append("the value '")
                                               .append(item->string)
                                               .append("' is in the list two times"));
            continue;
        }
        if (const std::expected<void, Error> added =
                values.push_back(ValueDefinition{.name = item->string, .position = item->position});
            !added) {
            return added;
        }
        ++param.value_count;
    }
    return {};
}

// Reads the `default` of a parameter, after its range or its values.
void read_param_default(const TomlValue& value, ParamDefinition& param,
                        std::span<const ValueDefinition> values, Reporter& reporter) noexcept {
    if (param.kind == ParamKind::named) {
        if (value.type == TomlType::string) {
            for (std::uint32_t index = 0; index < param.value_count; ++index) {
                if (values[param.first_value + index].name == value.string) {
                    param.default_value = index;
                    return;
                }
            }
        }
        reporter.error(value.position,
                       MessageBuilder().append("'default' must be one of the values"));
        return;
    }
    double number = 0.0;
    if (!number_value(value, number) || std::isnan(number) || number < param.min ||
        number > param.max) {
        reporter.error(value.position,
                       MessageBuilder().append("'default' must be a number in the range"));
        return;
    }
    param.default_value = number;
}

// Reads one [events.EVENT.params.NAME] table into `param`.
std::expected<void, Error> read_param(const TomlValue& table, ParamDefinition& param,
                                      Array<ValueDefinition>& values, Reporter& reporter) noexcept {
    if (table.type != TomlType::table) {
        reporter.error(table.position, MessageBuilder()
                                           .append("the parameter '")
                                           .append(table.key)
                                           .append("' must be a table"));
        return {};
    }
    if (table.key.empty()) {
        reporter.error(table.key_position,
                       MessageBuilder().append("a parameter name cannot be empty"));
    }
    const TomlValue* range = table.find("range");
    const TomlValue* list = table.find("values");
    if (range != nullptr && list != nullptr) {
        reporter.error(table.key_position, MessageBuilder()
                                               .append("the parameter '")
                                               .append(table.key)
                                               .append("' must have 'range' or 'values', not "
                                                       "both"));
        return {};
    }
    if (range == nullptr && list == nullptr) {
        reporter.error(table.key_position, MessageBuilder()
                                               .append("the parameter '")
                                               .append(table.key)
                                               .append("' needs 'range' or 'values'"));
        return {};
    }
    if (range != nullptr) {
        read_param_range(*range, param, reporter);
        param.default_value = param.min;
    } else {
        param.kind = ParamKind::named;
        if (const std::expected<void, Error> read =
                read_param_values(*list, param, values, reporter);
            !read) {
            return read;
        }
    }
    for (const TomlValue* key = table.first_child; key != nullptr; key = key->next) {
        if (key->key == "default") {
            read_param_default(*key, param, values.span(), reporter);
        } else if (key->key == "smoothing") {
            if (param.kind == ParamKind::named) {
                reporter.error(
                    key->key_position,
                    MessageBuilder().append("'smoothing' is only for a number parameter"));
            } else {
                read_seconds(*key, param.smoothing_seconds, reporter);
            }
        } else if (key->key != "range" && key->key != "values") {
            reporter.unknown_key(*key);
        }
    }
    return {};
}

// Reads the [events.EVENT.params] table into `params`, at most
// max_event_params parameters.
std::expected<void, Error> read_params(const TomlValue& table, EventDefinition& event,
                                       EventFileDefinition& file, Reporter& reporter) noexcept {
    if (table.type != TomlType::table) {
        reporter.error(table.position, MessageBuilder().append("'params' must be a table"));
        return {};
    }
    event.first_param = static_cast<std::uint32_t>(file.params.size());
    for (const TomlValue* item = table.first_child; item != nullptr; item = item->next) {
        if (event.param_count == max_event_params) {
            reporter.error(item->key_position,
                           MessageBuilder().append("an event can have at most 8 parameters"));
            return {};
        }
        ParamDefinition param{.name = item->key, .position = item->key_position};
        if (const std::expected<void, Error> read = read_param(*item, param, file.values, reporter);
            !read) {
            return read;
        }
        if (const std::expected<void, Error> added = file.params.push_back(param); !added) {
            return added;
        }
        ++event.param_count;
    }
    return {};
}

// The index in the parameters of `event` of the one that `key` names, or
// max_event_params when `key` names none.
std::uint32_t find_param(const TomlValue& key, const EventDefinition& event,
                         const EventFileDefinition& file) noexcept {
    for (std::uint32_t index = 0; key.type == TomlType::string && index < event.param_count;
         ++index) {
        if (file.params[event.first_param + index].name == key.string) {
            return index;
        }
    }
    return max_event_params;
}

// Reads the `points` of a curve on `param`: [x, y] pairs with x going up
// inside the range of the parameter and y inside `lowest`..`highest`.
std::expected<void, Error> read_points(const TomlValue& list, const ParamDefinition& param,
                                       double lowest, double highest, std::string_view range_text,
                                       CurveDefinition& curve, Array<CurvePoint>& points,
                                       Reporter& reporter) noexcept {
    const auto form_error = [&](const TomlValue& item) noexcept {
        reporter.error(item.position, MessageBuilder().append(
                                          "'points' must be a list of one or more [x, y] pairs"));
    };
    if (list.type != TomlType::array || list.first_child == nullptr) {
        form_error(list);
        return {};
    }
    curve.first_point = static_cast<std::uint32_t>(points.size());
    for (const TomlValue* item = list.first_child; item != nullptr; item = item->next) {
        if (curve.point_count == max_curve_points) {
            reporter.error(list.position,
                           MessageBuilder().append("a curve can have at most 64 points"));
            return {};
        }
        const TomlValue* x_value = item->first_child;
        const TomlValue* y_value = x_value == nullptr ? nullptr : x_value->next;
        CurvePoint point;
        if (item->type != TomlType::array || y_value == nullptr || y_value->next != nullptr ||
            !number_value(*x_value, point.x) || !number_value(*y_value, point.y) ||
            !std::isfinite(point.x) || !std::isfinite(point.y)) {
            form_error(*item);
            return {};
        }
        if (curve.point_count > 0 && point.x <= points[points.size() - 1].x) {
            reporter.error(item->position,
                           MessageBuilder().append("the x values of 'points' must go up"));
            return {};
        }
        if (point.x < param.min || point.x > param.max) {
            reporter.error(item->position, MessageBuilder()
                                               .append("each x of 'points' must be in the range "
                                                       "of '")
                                               .append(param.name)
                                               .append("'"));
            return {};
        }
        if (point.y < lowest || point.y > highest) {
            reporter.error(
                item->position,
                MessageBuilder().append("each y of 'points' must be from ").append(range_text));
            return {};
        }
        if (const std::expected<void, Error> added = points.push_back(point); !added) {
            return added;
        }
        ++curve.point_count;
    }
    return {};
}

// Reads one curve table of an event whose parameters are read.
std::expected<void, Error> read_curve(const TomlValue& table, const EventDefinition& event,
                                      EventFileDefinition& file, Reporter& reporter) noexcept {
    const TomlValue* param_key = table.find("param");
    const TomlValue* target_key = table.find("target");
    const TomlValue* points_key = table.find("points");
    for (const TomlValue* key = table.first_child; key != nullptr; key = key->next) {
        if (key != param_key && key != target_key && key != points_key) {
            reporter.unknown_key(*key);
        }
    }
    const auto missing = [&](std::string_view key) noexcept {
        reporter.error(table.position,
                       MessageBuilder().append("a curve needs '").append(key).append("'"));
    };
    if (param_key == nullptr) {
        missing("param");
        return {};
    }
    CurveDefinition curve{.param = find_param(*param_key, event, file), .position = table.position};
    if (curve.param == max_event_params) {
        reporter.error(
            param_key->position,
            MessageBuilder().append("'param' must be the name of a parameter of the event"));
        return {};
    }
    const ParamDefinition* param = &file.params[event.first_param + curve.param];
    if (param->kind == ParamKind::named) {
        reporter.error(param_key->position, MessageBuilder()
                                                .append("a curve needs a number parameter; '")
                                                .append(param->name)
                                                .append("' has names"));
        return {};
    }
    if (target_key == nullptr) {
        missing("target");
        return {};
    }
    struct Target {
        double lowest;
        double highest;
        std::string_view range_text;
    };
    Target limits{};
    constexpr std::array<NamedValue<CurveTarget>, 4> names = {
        NamedValue<CurveTarget>{.name = "volume_db", .value = CurveTarget::volume_db},
        NamedValue<CurveTarget>{.name = "pitch_semitones", .value = CurveTarget::pitch_semitones},
        NamedValue<CurveTarget>{.name = "low_pass_hz", .value = CurveTarget::low_pass_hz},
        NamedValue<CurveTarget>{.name = "high_pass_hz", .value = CurveTarget::high_pass_hz},
    };
    if (!read_name(*target_key, names,
                   "'volume_db', 'pitch_semitones', 'low_pass_hz' or 'high_pass_hz'", curve.target,
                   reporter)) {
        return {};
    }
    switch (curve.target) {
    case CurveTarget::volume_db:
        limits =
            Target{.lowest = min_volume_db, .highest = max_volume_db, .range_text = "-96 to 24"};
        break;
    case CurveTarget::pitch_semitones:
        limits = Target{
            .lowest = min_pitch_semitones,
            .highest = max_pitch_semitones,
            .range_text = "-24 to 24",
        };
        break;
    case CurveTarget::low_pass_hz:
    case CurveTarget::high_pass_hz:
        limits = Target{
            .lowest = min_curve_cutoff_hz,
            .highest = max_curve_cutoff_hz,
            .range_text = "10 to 20000",
        };
        break;
    }
    if (points_key == nullptr) {
        missing("points");
        return {};
    }
    const std::size_t points_before = file.points.size();
    const bool failed_before = reporter.failed();
    if (const std::expected<void, Error> read =
            read_points(*points_key, *param, limits.lowest, limits.highest, limits.range_text,
                        curve, file.points, reporter);
        !read) {
        return read;
    }
    if (reporter.failed() && !failed_before) {
        file.points.truncate(points_before);
        return {};
    }
    return file.curves.push_back(curve);
}

// Reads the `curves` of an event, a list of tables, after its parameters.
std::expected<void, Error> read_curves(const TomlValue& list, EventDefinition& event,
                                       EventFileDefinition& file, Reporter& reporter) noexcept {
    event.first_curve = static_cast<std::uint32_t>(file.curves.size());
    if (list.type != TomlType::array) {
        reporter.error(list.position, MessageBuilder().append("'curves' must be a list of tables"));
        return {};
    }
    for (const TomlValue* item = list.first_child; item != nullptr; item = item->next) {
        if (item->type != TomlType::table) {
            reporter.error(item->position,
                           MessageBuilder().append("'curves' must be a list of tables"));
            continue;
        }
        if (event.curve_count == max_event_curves) {
            reporter.error(item->position,
                           MessageBuilder().append("an event can have at most 16 curves"));
            return {};
        }
        const std::size_t curves_before = file.curves.size();
        if (const std::expected<void, Error> read = read_curve(*item, event, file, reporter);
            !read) {
            return read;
        }
        event.curve_count += static_cast<std::uint32_t>(file.curves.size() - curves_before);
    }
    return {};
}

// Warns about each value of the sound set parameter of an event that plays
// no sound: it has no sound set, and the event has no `sounds`.
void warn_values_without_sets(const TomlValue& table, const EventDefinition& event,
                              const EventFileDefinition& file, const Reporter& reporter) noexcept {
    const ParamDefinition& param = file.params[event.first_param + event.set_param];
    if (event.variant_count > 0) {
        return;
    }
    for (std::uint32_t value = 0; value < param.value_count; ++value) {
        bool has_set = false;
        for (std::uint32_t index = 0; index < event.set_count; ++index) {
            const SoundSetDefinition& set = file.sets[event.first_set + index];
            has_set = has_set || (set.value == value && set.variant_count > 0);
        }
        if (!has_set) {
            reporter.warning(table.key_position,
                             MessageBuilder()
                                 .append("the value '")
                                 .append(file.values[param.first_value + value].name)
                                 .append("' of '")
                                 .append(param.name)
                                 .append("' has no sound set and the event has no 'sounds'; it "
                                         "plays no sound"));
        }
    }
}

// Reads the `sound_sets` table of an event, after its parameters and its
// sounds.
std::expected<void, Error> read_sound_sets(const TomlValue& table, EventDefinition& event,
                                           EventFileDefinition& file, Reporter& reporter) noexcept {
    if (table.type != TomlType::table) {
        reporter.error(table.position, MessageBuilder().append("'sound_sets' must be a table"));
        return {};
    }
    const TomlValue* param_key = table.find("param");
    if (param_key == nullptr) {
        reporter.error(table.position, MessageBuilder().append("'sound_sets' needs 'param'"));
        return {};
    }
    event.set_param = find_param(*param_key, event, file);
    if (event.set_param == max_event_params) {
        reporter.error(
            param_key->position,
            MessageBuilder().append("'param' must be the name of a parameter of the event"));
        return {};
    }
    const ParamDefinition* param = &file.params[event.first_param + event.set_param];
    if (param->kind != ParamKind::named) {
        reporter.error(param_key->position, MessageBuilder()
                                                .append("sound sets need a named parameter; '")
                                                .append(param->name)
                                                .append("' is a number parameter"));
        return {};
    }
    event.first_set = static_cast<std::uint32_t>(file.sets.size());
    for (const TomlValue* key = table.first_child; key != nullptr; key = key->next) {
        if (key == param_key) {
            continue;
        }
        std::uint32_t value = 0;
        while (value < param->value_count &&
               file.values[param->first_value + value].name != key->key) {
            ++value;
        }
        if (value == param->value_count) {
            reporter.error(key->key_position, MessageBuilder()
                                                  .append("'")
                                                  .append(key->key)
                                                  .append("' is not a value of '")
                                                  .append(param->name)
                                                  .append("'"));
            continue;
        }
        SoundSetDefinition set{.value = value};
        if (const std::expected<void, Error> read = read_paths(
                *key, key->key, set.first_variant, set.variant_count, file.variants, reporter);
            !read) {
            return read;
        }
        if (const std::expected<void, Error> added = file.sets.push_back(set); !added) {
            return added;
        }
        ++event.set_count;
    }
    warn_values_without_sets(table, event, file, reporter);
    return {};
}

// Reads a number from `lowest` to `highest` into `out`, or gives an error.
void read_number_in(const TomlValue& value, double lowest, double highest,
                    std::string_view range_text, double& out, Reporter& reporter) noexcept {
    double number = 0.0;
    if (!number_value(value, number) || std::isnan(number) || number < lowest || number > highest) {
        reporter.error(value.position, MessageBuilder()
                                           .append("'")
                                           .append(value.key)
                                           .append("' must be a number from ")
                                           .append(range_text));
        return;
    }
    out = number;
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
    } else if (key.key == "loop_start") {
        std::uint32_t frame = 0;
        if (read_whole_number(key, max_loop_frame, "0 to 4294967295", frame, reporter)) {
            LoopPoints points = settings.loop_points.value_or(LoopPoints());
            points.start = frame;
            settings.loop_points = points;
        }
    } else if (key.key == "loop_end") {
        std::uint32_t frame = 0;
        if (key.type == TomlType::integer && key.integer == 0) {
            reporter.error(key.position,
                           MessageBuilder().append("'loop_end' must be after the first frame"));
        } else if (read_whole_number(key, max_loop_frame, "1 to 4294967295", frame, reporter)) {
            LoopPoints points = settings.loop_points.value_or(LoopPoints());
            points.end = frame;
            settings.loop_points = points;
        }
    } else if (key.key == "loop_exit") {
        constexpr std::array<NamedValue<LoopExit>, 2> names = {
            NamedValue<LoopExit>{.name = "pass_end", .value = LoopExit::pass_end},
            NamedValue<LoopExit>{.name = "now", .value = LoopExit::now},
        };
        read_name(key, names, "'pass_end' or 'now'", settings.loop_exit, reporter);
    } else if (key.key == "loop_exit_fade") {
        read_number_in(key, 0.0, max_loop_exit_fade_seconds, "0 to 1",
                       settings.loop_exit_fade_seconds, reporter);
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

// Reads a distance, more than 0, into `out`, or gives an error.
void read_distance(const TomlValue& value, double& out, Reporter& reporter) noexcept {
    double number = 0.0;
    if (!number_value(value, number) || !std::isfinite(number) || number <= 0.0) {
        reporter.error(value.position, MessageBuilder().append("'").append(value.key).append(
                                           "' must be a distance more than 0"));
        return;
    }
    out = number;
}

// Reads the `attenuation` of a spatial table: a name, or [distance, dB]
// points with the distances going up.
std::expected<void, Error> read_attenuation(const TomlValue& value, SpatialDefinition& spatial,
                                            Array<CurvePoint>& points,
                                            Reporter& reporter) noexcept {
    if (value.type == TomlType::string) {
        constexpr std::array<NamedValue<AttenuationKind>, 2> names = {
            NamedValue<AttenuationKind>{.name = "inverse", .value = AttenuationKind::inverse},
            NamedValue<AttenuationKind>{.name = "linear", .value = AttenuationKind::linear},
        };
        read_name(value, names, "'inverse', 'linear' or a list of [distance, dB] points",
                  spatial.attenuation, reporter);
        return {};
    }
    const auto form_error = [&](const TomlValue& item) noexcept {
        reporter.error(item.position,
                       MessageBuilder().append("'attenuation' must be 'inverse', 'linear' or a "
                                               "list of [distance, dB] points"));
    };
    if (value.type != TomlType::array || value.first_child == nullptr) {
        form_error(value);
        return {};
    }
    spatial.first_point = static_cast<std::uint32_t>(points.size());
    std::uint32_t count = 0;
    for (const TomlValue* item = value.first_child; item != nullptr; item = item->next) {
        if (count == max_curve_points) {
            reporter.error(value.position,
                           MessageBuilder().append("'attenuation' can have at most 64 points"));
            return {};
        }
        const TomlValue* x_value = item->first_child;
        const TomlValue* y_value = x_value == nullptr ? nullptr : x_value->next;
        CurvePoint point;
        if (item->type != TomlType::array || y_value == nullptr || y_value->next != nullptr ||
            !number_value(*x_value, point.x) || !number_value(*y_value, point.y)) {
            form_error(*item);
            return {};
        }
        if (!std::isfinite(point.x) || point.x < 0.0) {
            reporter.error(item->position, MessageBuilder().append(
                                               "each distance of 'attenuation' must be 0 or more"));
            return {};
        }
        if (count > 0 && point.x <= points[points.size() - 1].x) {
            reporter.error(item->position,
                           MessageBuilder().append("the distances of 'attenuation' must go up"));
            return {};
        }
        if (std::isnan(point.y) || point.y < min_volume_db || point.y > 0.0) {
            reporter.error(item->position, MessageBuilder().append(
                                               "each dB of 'attenuation' must be from -96 to 0"));
            return {};
        }
        if (const std::expected<void, Error> added = points.push_back(point); !added) {
            return added;
        }
        ++count;
    }
    spatial.attenuation = AttenuationKind::points;
    spatial.point_count = count;
    return {};
}

// The keys of a spatial table that the checks of more than one key point
// to, or null for a key that the table does not have.
struct SpatialKeys {
    const TomlValue* min = nullptr;
    const TomlValue* max = nullptr;
    const TomlValue* inner = nullptr;
    const TomlValue* outer = nullptr;
};

// Checks the keys of a spatial table that depend on each other.
void check_spatial(const SpatialDefinition& spatial, const SpatialKeys& keys,
                   Reporter& reporter) noexcept {
    if (spatial.attenuation == AttenuationKind::points) {
        for (const TomlValue* key : std::array{keys.min, keys.max}) {
            if (key != nullptr) {
                reporter.error(key->key_position,
                               MessageBuilder().append("'").append(key->key).append(
                                   "' is not used with attenuation points"));
            }
        }
    } else if (spatial.min_distance >= spatial.max_distance) {
        // The defaults are in order, so the table has one of the two keys.
        const TomlValue& key = keys.max != nullptr ? *keys.max : *keys.min;
        reporter.error(key.key_position, MessageBuilder().append(
                                             "'max_distance' must be more than 'min_distance' (the "
                                             "defaults are 1 and 100)"));
    }
    if (spatial.cone.inner_degrees > spatial.cone.outer_degrees) {
        // The defaults are equal, so the table has one of the two keys.
        const TomlValue& key = keys.inner != nullptr ? *keys.inner : *keys.outer;
        reporter.error(key.key_position,
                       MessageBuilder().append(
                           "'cone_inner_degrees' must not be more than 'cone_outer_degrees' (the "
                           "default of each is 360)"));
    }
}

// Reads the `spatial` table of an event: the event is a 3D event.
std::expected<void, Error> read_spatial(const TomlValue& table, SpatialDefinition& spatial,
                                        Array<CurvePoint>& points, Reporter& reporter) noexcept {
    if (table.type != TomlType::table) {
        reporter.error(table.position, MessageBuilder().append("'spatial' must be a table"));
        return {};
    }
    spatial.enabled = true;
    const TomlValue* min_key = nullptr;
    const TomlValue* max_key = nullptr;
    const TomlValue* inner_key = nullptr;
    const TomlValue* outer_key = nullptr;
    for (const TomlValue* key = table.first_child; key != nullptr; key = key->next) {
        if (key->key == "min_distance") {
            min_key = key;
            read_distance(*key, spatial.min_distance, reporter);
        } else if (key->key == "max_distance") {
            max_key = key;
            read_distance(*key, spatial.max_distance, reporter);
        } else if (key->key == "attenuation") {
            if (const std::expected<void, Error> read =
                    read_attenuation(*key, spatial, points, reporter);
                !read) {
                return read;
            }
        } else if (key->key == "doppler") {
            read_number_in(*key, 0.0, max_doppler, "0 to 10", spatial.doppler, reporter);
        } else if (key->key == "cone_inner_degrees") {
            inner_key = key;
            read_number_in(*key, 0.0, full_cone_degrees, "0 to 360", spatial.cone.inner_degrees,
                           reporter);
        } else if (key->key == "cone_outer_degrees") {
            outer_key = key;
            read_number_in(*key, 0.0, full_cone_degrees, "0 to 360", spatial.cone.outer_degrees,
                           reporter);
        } else if (key->key == "cone_outer_volume_db") {
            read_number_in(*key, min_volume_db, 0.0, "-96 to 0", spatial.cone.outer_volume_db,
                           reporter);
        } else {
            reporter.unknown_key(*key);
        }
    }
    check_spatial(
        spatial,
        SpatialKeys{.min = min_key, .max = max_key, .inner = inner_key, .outer = outer_key},
        reporter);
    return {};
}

// Reads the curves and the sound sets of an event whose parameters are read:
// the keys `curves` and `sound_sets`, or null for a key that the event does
// not have.
std::expected<void, Error> read_param_tables(const TomlValue* curves, const TomlValue* sound_sets,
                                             EventDefinition& event, EventFileDefinition& file,
                                             Reporter& reporter) noexcept {
    if (curves != nullptr) {
        if (const std::expected<void, Error> read = read_curves(*curves, event, file, reporter);
            !read) {
            return read;
        }
    }
    if (sound_sets != nullptr) {
        return read_sound_sets(*sound_sets, event, file, reporter);
    }
    return {};
}

// Checks the loop points of the event in `table`, after all its keys.
void check_loop_points(const TomlValue& table, const EventSettings& settings,
                       Reporter& reporter) noexcept {
    if (!settings.loop_points) {
        return;
    }
    const TomlValue* first = nullptr;
    const TomlValue* end = nullptr;
    for (const TomlValue* key = table.first_child; key != nullptr; key = key->next) {
        if (key->key == "loop_start" || key->key == "loop_end") {
            first = first == nullptr ? key : first;
            end = key->key == "loop_end" ? key : end;
        }
    }
    const LoopPoints& points = *settings.loop_points;
    if (points.end > 0 && points.start >= points.end && end != nullptr) {
        reporter.error(end->position,
                       MessageBuilder().append("'loop_end' must be after 'loop_start'"));
    } else if (!settings.loop && first != nullptr) {
        reporter.warning(first->key_position, MessageBuilder()
                                                  .append("'")
                                                  .append(first->key)
                                                  .append("' does nothing with no 'loop = true'"));
    }
}

// Warns about a key for the end of the loop that does nothing in `table`.
void check_loop_exit(const TomlValue& table, const EventSettings& settings,
                     Reporter& reporter) noexcept {
    for (const TomlValue* key = table.first_child; key != nullptr; key = key->next) {
        const bool fade = key->key == "loop_exit_fade";
        if (key->key != "loop_exit" && !fade) {
            continue;
        }
        const std::string_view missing = !settings.loop ? "'loop = true'"
                                         : fade && settings.loop_exit != LoopExit::now
                                             ? "\"loop_exit = 'now'\""
                                             : "";
        if (!missing.empty()) {
            reporter.warning(key->key_position, MessageBuilder()
                                                    .append("'")
                                                    .append(key->key)
                                                    .append("' does nothing with no ")
                                                    .append(missing));
        }
    }
}

// Reads one [events.NAME] table into `event`.
std::expected<void, Error> read_event(const TomlValue& table, EventDefinition& event,
                                      EventFileDefinition& file, Reporter& reporter) noexcept {
    Array<VariantDefinition>& variants = file.variants;
    event.name = table.key;
    event.position = table.key_position;
    if (table.key.empty()) {
        reporter.error(table.key_position,
                       MessageBuilder().append("an event name cannot be empty"));
    }
    const TomlValue* sounds = nullptr;
    const TomlValue* curves = nullptr;
    const TomlValue* sound_sets = nullptr;
    for (const TomlValue* key = table.first_child; key != nullptr; key = key->next) {
        if (key->key == "sounds") {
            sounds = key;
            if (const std::expected<void, Error> read = read_paths(
                    *key, {}, event.first_variant, event.variant_count, variants, reporter);
                !read) {
                return read;
            }
        } else if (key->key == "bus") {
            read_bus(*key, event, reporter);
        } else if (key->key == "load") {
            read_load(*key, event, reporter);
        } else if (key->key == "curves") {
            curves = key;
        } else if (key->key == "sound_sets") {
            sound_sets = key;
        } else if (key->key == "params") {
            if (const std::expected<void, Error> read = read_params(*key, event, file, reporter);
                !read) {
                return read;
            }
        } else if (key->key == "spatial") {
            if (const std::expected<void, Error> read =
                    read_spatial(*key, event.spatial, file.points, reporter);
                !read) {
                return read;
            }
        } else if (!read_setting(*key, event.settings, reporter)) {
            reporter.unknown_key(*key);
        }
    }
    check_loop_points(table, event.settings, reporter);
    check_loop_exit(table, event.settings, reporter);
    // The curves name parameters, which can come later in the table.
    if (const std::expected<void, Error> read =
            read_param_tables(curves, sound_sets, event, file, reporter);
        !read) {
        return read;
    }
    if (sounds == nullptr && sound_sets == nullptr) {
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
            if (const std::expected<void, Error> read = read_event(*table, event, out, reporter);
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
