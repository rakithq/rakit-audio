#include "data/param_reader.hpp"

#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/event_settings.hpp"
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

// What a message calls the owner of parameters, and of their curves.
struct OwnerNames {
    std::string_view owner;
    std::string_view curves_owner;
    std::string_view params_owner;
    // The keys that tell the values of a parameter.
    std::string_view value_keys;
};

OwnerNames names_of(ParamOwner owner) noexcept {
    return owner == ParamOwner::event
               ? OwnerNames{
                     .owner = "an event",
                     .curves_owner = "an event",
                     .params_owner = "event",
                     .value_keys = "'range' or 'values'",
                 }
               : OwnerNames{
                     .owner = "a piece of music",
                     .curves_owner = "a layer",
                     .params_owner = "piece of music",
                     .value_keys = "'range'",
                 };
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

// Reads one table of `params`, [events.EVENT.params.NAME] or
// [music.PIECE.params.NAME], into `param`.
std::expected<void, Error> read_param(const TomlValue& table, ParamOwner owner,
                                      ParamDefinition& param, Array<ValueDefinition>& values,
                                      Reporter& reporter) noexcept {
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
    if (list != nullptr && owner == ParamOwner::music) {
        reporter.error(list->key_position,
                       MessageBuilder().append("a parameter of a piece of music needs 'range': it "
                                               "cannot have 'values'"));
        return {};
    }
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
                                               .append("' needs ")
                                               .append(names_of(owner).value_keys));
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

// Reads one curve table of an `owner` with the parameters `params`.
std::expected<void, Error> read_curve(const TomlValue& table, ParamOwner owner,
                                      std::span<const ParamDefinition> params,
                                      ParamDefinitions& lists, Reporter& reporter) noexcept {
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
    CurveDefinition curve{.param = find_param(*param_key, params), .position = table.position};
    if (curve.param == max_event_params) {
        reporter.error(param_key->position,
                       MessageBuilder()
                           .append("'param' must be the name of a parameter of the ")
                           .append(names_of(owner).params_owner));
        return {};
    }
    const ParamDefinition* param = &params[curve.param];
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
    if (owner == ParamOwner::music) {
        if (target_key->type != TomlType::string || target_key->string != "volume_db") {
            reporter.error(target_key->position,
                           MessageBuilder().append(
                               "'target' must be 'volume_db': a layer has no other target"));
            return {};
        }
        curve.target = CurveTarget::volume_db;
    } else if (!read_name(*target_key, names,
                          "'volume_db', 'pitch_semitones', 'low_pass_hz' or 'high_pass_hz'",
                          curve.target, reporter)) {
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
    const std::size_t points_before = lists.points.size();
    const bool failed_before = reporter.failed();
    if (const std::expected<void, Error> read =
            read_points(*points_key, *param, limits.lowest, limits.highest, limits.range_text,
                        curve, lists.points, reporter);
        !read) {
        return read;
    }
    if (reporter.failed() && !failed_before) {
        lists.points.truncate(points_before);
        return {};
    }
    return lists.curves.push_back(curve);
}

} // namespace

std::uint32_t find_param(const TomlValue& key, std::span<const ParamDefinition> params) noexcept {
    for (std::uint32_t index = 0; key.type == TomlType::string && index < params.size(); ++index) {
        if (params[index].name == key.string) {
            return index;
        }
    }
    return max_event_params;
}

std::expected<void, Error> read_params(const TomlValue& table, ParamOwner owner,
                                       std::uint32_t& first, std::uint32_t& count,
                                       ParamDefinitions& lists, Reporter& reporter) noexcept {
    if (table.type != TomlType::table) {
        reporter.error(table.position, MessageBuilder().append("'params' must be a table"));
        return {};
    }
    first = static_cast<std::uint32_t>(lists.params.size());
    for (const TomlValue* item = table.first_child; item != nullptr; item = item->next) {
        if (count == max_event_params) {
            reporter.error(item->key_position, MessageBuilder()
                                                   .append(names_of(owner).owner)
                                                   .append(" can have at most 8 parameters"));
            return {};
        }
        ParamDefinition param{.name = item->key, .position = item->key_position};
        if (const std::expected<void, Error> read =
                read_param(*item, owner, param, lists.values, reporter);
            !read) {
            return read;
        }
        if (const std::expected<void, Error> added = lists.params.push_back(param); !added) {
            return added;
        }
        ++count;
    }
    return {};
}

std::expected<void, Error> read_curves(const TomlValue& list, ParamOwner owner,
                                       std::span<const ParamDefinition> params,
                                       std::uint32_t& first, std::uint32_t& count,
                                       ParamDefinitions& lists, Reporter& reporter) noexcept {
    first = static_cast<std::uint32_t>(lists.curves.size());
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
        if (count == max_event_curves) {
            reporter.error(item->position, MessageBuilder()
                                               .append(names_of(owner).curves_owner)
                                               .append(" can have at most 16 curves"));
            return {};
        }
        const std::size_t curves_before = lists.curves.size();
        if (const std::expected<void, Error> read =
                read_curve(*item, owner, params, lists, reporter);
            !read) {
            return read;
        }
        count += static_cast<std::uint32_t>(lists.curves.size() - curves_before);
    }
    return {};
}

} // namespace rakit::audio::data
