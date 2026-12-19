#include "data/mix_reader.hpp"

#include "core/array.hpp"
#include "core/bus_value.hpp"
#include "core/diagnostics.hpp"
#include "core/effects.hpp"
#include "core/error.hpp"
#include "core/event_settings.hpp"
#include "core/plugins.hpp"
#include "core/reverb.hpp"
#include "data/reader_support.hpp"
#include "data/toml.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>
#include <utility>

namespace rakit::audio::data {
namespace {

constexpr double min_volume_db = -96.0;
constexpr double max_volume_db = 24.0;
constexpr std::string_view cutoff_range = "10 to 0.45 times the sample rate";
constexpr double min_ceiling_db = -60.0;
constexpr double max_ceiling_db = 0.0;
constexpr double min_release_ms = 1.0;
constexpr double max_release_ms = 10000.0;
constexpr double max_duck_db = 96.0;
constexpr double max_duck_ms = 10000.0;
constexpr double max_fade_ms = 60000.0;
constexpr double min_decay_seconds = 0.1;
constexpr double max_decay_seconds = 20.0;
// The depth of a bus whose parents do not reach the master bus.
constexpr std::uint32_t unknown_depth = 0;

// A set of buses, as one bit for each bus index.
constexpr std::size_t bits_per_word = 64;
using BusSet = std::array<std::uint64_t, max_buses / bits_per_word>;

void insert(BusSet& set, std::uint32_t bus) noexcept {
    std::span(set)[bus / bits_per_word] |= std::uint64_t{1} << (bus % bits_per_word);
}

bool contains(const BusSet& set, std::uint32_t bus) noexcept {
    return ((std::span(set)[bus / bits_per_word] >> (bus % bits_per_word)) & 1U) != 0;
}

// Reads a number from `lowest` to `highest` into `out`. On another value,
// gives the error "'KEY' must be a number from RANGE_TEXT".
void read_number(const TomlValue& value, double lowest, double highest, std::string_view range_text,
                 double& out, Reporter& reporter) noexcept {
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

void read_limiter(const TomlValue& table, MixDefinition& out, Reporter& reporter) noexcept {
    if (table.type != TomlType::table) {
        reporter.error(table.position, MessageBuilder().append("'limiter' must be a table"));
        return;
    }
    out.has_limiter = true;
    for (const TomlValue* key = table.first_child; key != nullptr; key = key->next) {
        if (key->key == "ceiling_db") {
            read_number(*key, min_ceiling_db, max_ceiling_db, "-60 to 0", out.limiter.ceiling_db,
                        reporter);
        } else if (key->key == "release_ms") {
            read_number(*key, min_release_ms, max_release_ms, "1 to 10000", out.limiter.release_ms,
                        reporter);
        } else {
            reporter.unknown_key(*key);
        }
    }
}

void read_reverb(const TomlValue& table, bool master, BusDefinition& bus,
                 Reporter& reporter) noexcept {
    if (master) {
        reporter.error(table.position,
                       MessageBuilder().append("the master bus cannot have a reverb: a "
                                               "reverb bus plays no dry sound"));
        return;
    }
    if (table.type != TomlType::table) {
        reporter.error(table.position, MessageBuilder().append("'reverb' must be a table"));
        return;
    }
    bus.has_reverb = true;
    for (const TomlValue* key = table.first_child; key != nullptr; key = key->next) {
        if (key->key == "decay_seconds") {
            read_number(*key, min_decay_seconds, max_decay_seconds, "0.1 to 20",
                        bus.reverb.decay_seconds, reporter);
        } else if (key->key == "room_size") {
            read_number(*key, 0.0, 1.0, "0 to 1", bus.reverb.room_size, reporter);
        } else if (key->key == "damping") {
            read_number(*key, 0.0, 1.0, "0 to 1", bus.reverb.damping, reporter);
        } else if (key->key == "pre_delay_ms") {
            read_number(*key, 0.0, max_pre_delay_ms, "0 to 200", bus.reverb.pre_delay_ms, reporter);
        } else {
            reporter.unknown_key(*key);
        }
    }
}

// The effect plug-in with `name` in `types`, or null.
EffectType* find_effect_type(std::span<EffectType* const> types, std::string_view name) noexcept {
    for (EffectType* type : types) {
        if (type->name() == name) {
            return type;
        }
    }
    return nullptr;
}

// Reads one table of the list `effects` of a bus. Gives false when it has an
// error.
bool read_effect(const TomlValue& table, std::span<EffectType* const> types,
                 EffectDefinition& effect, Reporter& reporter) noexcept {
    const TomlValue* type_value = table.find("type");
    if (type_value == nullptr || type_value->type != TomlType::string) {
        reporter.error(
            type_value == nullptr ? table.position : type_value->position,
            MessageBuilder().append("an effect must have a 'type': the name of an effect plug-in"));
        return false;
    }
    const EffectType* type = find_effect_type(types, type_value->string);
    if (type == nullptr) {
        reporter.error(type_value->position, MessageBuilder()
                                                 .append("unknown effect type '")
                                                 .append(type_value->string)
                                                 .append("': no effect plug-in has this name"));
        return false;
    }
    effect.type = static_cast<std::uint32_t>(std::ranges::find(types, type) - types.begin());
    const std::span<const EffectSetting> settings = type->settings();
    for (std::size_t index = 0; index < settings.size(); ++index) {
        effect.settings.at(index) = settings[index].default_value;
    }
    bool good = true;
    for (const TomlValue* key = table.first_child; key != nullptr; key = key->next) {
        if (key == type_value) {
            continue;
        }
        const auto setting = std::ranges::find_if(
            settings, [&](const EffectSetting& known) noexcept { return known.name == key->key; });
        if (setting == settings.end()) {
            reporter.unknown_key(*key);
            continue;
        }
        double number = 0.0;
        if (!number_value(*key, number) || std::isnan(number) ||
            number < static_cast<double>(setting->min_value) ||
            number > static_cast<double>(setting->max_value)) {
            reporter.error(key->position,
                           MessageBuilder()
                               .append("'")
                               .append(key->key)
                               .append("' must be a number in the range of the effect '")
                               .append(type->name())
                               .append("'"));
            good = false;
            continue;
        }
        effect.settings.at(static_cast<std::size_t>(setting - settings.begin())) =
            static_cast<float>(number);
    }
    return good;
}

// Reads the list `effects` of a bus, the tables [[bus.NAME.effects]].
std::expected<void, Error> read_effects(const TomlValue& list, std::span<EffectType* const> types,
                                        BusDefinition& bus, MixDefinition& out,
                                        Reporter& reporter) noexcept {
    if (list.type != TomlType::array) {
        reporter.error(list.position,
                       MessageBuilder().append("'effects' must be a list of tables"));
        return {};
    }
    bus.first_effect = static_cast<std::uint32_t>(out.effects.size());
    for (const TomlValue* table = list.first_child; table != nullptr; table = table->next) {
        if (table->type != TomlType::table) {
            reporter.error(table->position,
                           MessageBuilder().append("'effects' must be a list of tables"));
            continue;
        }
        if (bus.effect_count == max_bus_effects) {
            reporter.error(table->position,
                           MessageBuilder().append("a bus can have at most 8 effects"));
            break;
        }
        EffectDefinition effect{.position = table->position};
        if (!read_effect(*table, types, effect, reporter)) {
            continue;
        }
        if (const std::expected<void, Error> added = out.effects.push_back(effect); !added) {
            return added;
        }
        ++bus.effect_count;
    }
    return {};
}

// Checks the key `parent` of a bus. read_parents() reads it later, when all
// buses are known.
void check_parent(const TomlValue& key, bool master, Reporter& reporter) noexcept {
    if (master) {
        reporter.error(key.position, MessageBuilder().append("the master bus has no parent"));
    } else if (key.type != TomlType::string) {
        reporter.error(key.position, MessageBuilder().append("'parent' must be the name of a bus"));
    }
}

// Checks the key `sends` of a bus. read_sends() reads it later, when all
// buses are known.
void check_sends(const TomlValue& key, bool master, Reporter& reporter) noexcept {
    if (master) {
        reporter.error(key.position, MessageBuilder().append("the master bus cannot have sends"));
    } else if (key.type != TomlType::table) {
        reporter.error(key.position, MessageBuilder().append("'sends' must be a table"));
    }
}

// Reads the keys of the table of one bus, except the parent name and the
// sends, which read_parents() and read_sends() read when all buses are known.
std::expected<void, Error> read_bus(const TomlValue& table, bool master, double sample_rate,
                                    std::span<EffectType* const> effect_types, BusDefinition& bus,
                                    MixDefinition& out, Reporter& reporter) noexcept {
    const double max_cutoff = max_cutoff_hz(sample_rate);
    for (const TomlValue* key = table.first_child; key != nullptr; key = key->next) {
        if (key->key == "parent") {
            check_parent(*key, master, reporter);
        } else if (key->key == "volume_db") {
            read_number(*key, min_volume_db, max_volume_db, "-96 to 24", bus.volume_db, reporter);
        } else if (key->key == "low_pass_hz") {
            read_number(*key, min_cutoff_hz, max_cutoff, cutoff_range, bus.low_pass_hz, reporter);
        } else if (key->key == "high_pass_hz") {
            read_number(*key, min_cutoff_hz, max_cutoff, cutoff_range, bus.high_pass_hz, reporter);
        } else if (key->key == "limiter") {
            if (master) {
                read_limiter(*key, out, reporter);
            } else {
                reporter.error(key->position,
                               MessageBuilder().append("only the master bus can have a limiter"));
            }
        } else if (key->key == "reverb") {
            read_reverb(*key, master, bus, reporter);
        } else if (key->key == "sends") {
            check_sends(*key, master, reporter);
        } else if (key->key == "effects") {
            if (const std::expected<void, Error> read =
                    read_effects(*key, effect_types, bus, out, reporter);
                !read) {
                return read;
            }
        } else {
            reporter.unknown_key(*key);
        }
    }
    return {};
}

// The index of the bus with `name` in `buses`, or no_bus.
std::uint32_t find_bus(std::span<const BusDefinition> buses, std::string_view name) noexcept {
    for (std::size_t index = 0; index < buses.size(); ++index) {
        if (buses[index].name == name) {
            return static_cast<std::uint32_t>(index);
        }
    }
    return BusDefinition::no_bus;
}

// Sets the parent of each bus other than the master bus from its `parent`
// key, or to the master bus when it has none. `tables` holds the TOML table
// of each bus.
void read_parents(std::span<BusDefinition> buses, std::span<const TomlValue* const> tables,
                  Reporter& reporter) noexcept {
    for (std::size_t index = 1; index < buses.size(); ++index) {
        const TomlValue* parent = tables[index]->find("parent");
        if (parent == nullptr) {
            buses[index].parent = 0;
        } else if (parent->type == TomlType::string) {
            buses[index].parent = find_bus(buses, parent->string);
            if (buses[index].parent == BusDefinition::no_bus) {
                reporter.error(parent->position, MessageBuilder()
                                                     .append("unknown parent bus '")
                                                     .append(parent->string)
                                                     .append("'"));
            }
        }
    }
}

// Reads the sends of each bus other than the master bus into `out`, in the
// order of the buses. `tables` holds the TOML table of each bus.
std::expected<void, Error> read_sends(MixDefinition& out, std::span<const TomlValue* const> tables,
                                      Reporter& reporter) noexcept {
    const std::span<BusDefinition> buses = out.buses.span();
    for (std::size_t index = 1; index < buses.size(); ++index) {
        BusDefinition& bus = buses[index];
        bus.first_send = static_cast<std::uint32_t>(out.sends.size());
        const TomlValue* sends = tables[index]->find("sends");
        if (sends == nullptr || sends->type != TomlType::table) {
            continue;
        }
        for (const TomlValue* key = sends->first_child; key != nullptr; key = key->next) {
            SendDefinition send{
                .target = find_bus(buses, key->key),
                .level_db = 0.0,
                .position = key->key_position,
            };
            read_number(*key, min_volume_db, max_volume_db, "-96 to 24", send.level_db, reporter);
            if (send.target == BusDefinition::no_bus) {
                reporter.error(key->key_position, MessageBuilder()
                                                      .append("unknown bus '")
                                                      .append(key->key)
                                                      .append("' in the sends of the bus '")
                                                      .append(bus.name)
                                                      .append("'"));
                continue;
            }
            if (const std::expected<void, Error> added = out.sends.push_back(send); !added) {
                return added;
            }
            ++bus.send_count;
        }
    }
    return {};
}

// The bus that `value` names in a ducking rule, or no_bus after an error.
std::uint32_t read_rule_bus(const TomlValue& value, std::span<const BusDefinition> buses,
                            Reporter& reporter) noexcept {
    if (value.type != TomlType::string) {
        reporter.error(value.position, MessageBuilder().append("'").append(value.key).append(
                                           "' must be the name of a bus"));
        return BusDefinition::no_bus;
    }
    const std::uint32_t bus = find_bus(buses, value.string);
    if (bus == BusDefinition::no_bus) {
        reporter.error(value.position, MessageBuilder()
                                           .append("unknown bus '")
                                           .append(value.string)
                                           .append("' in a ducking rule"));
    }
    return bus;
}

// True when `bus` is below `above` in the tree. A loop of parents, which is
// an error of its own, ends the walk.
bool is_below(std::span<const BusDefinition> buses, std::uint32_t bus,
              std::uint32_t above) noexcept {
    for (std::size_t steps = 0; steps < buses.size(); ++steps) {
        bus = buses[bus].parent;
        if (bus == above || bus == BusDefinition::no_bus) {
            return bus == above;
        }
    }
    return false;
}

// Gives an error when the sounds that start the rule are on its target, or
// the other way: the rule would make its own sounds quieter.
void check_rule_buses(const DuckingDefinition& rule, std::span<const BusDefinition> buses,
                      SourcePosition position, Reporter& reporter) noexcept {
    MessageBuilder message;
    message.append("a ducking rule cannot make its own sounds quieter: ");
    if (rule.when == rule.target) {
        reporter.error(position, message.append("'when' and 'target' are the same bus"));
        return;
    }
    const bool when_below = is_below(buses, rule.when, rule.target);
    if (when_below || is_below(buses, rule.target, rule.when)) {
        const std::uint32_t below = when_below ? rule.when : rule.target;
        const std::uint32_t above = when_below ? rule.target : rule.when;
        reporter.error(position, message.append("the bus '")
                                     .append(buses[below].name)
                                     .append("' is below the bus '")
                                     .append(buses[above].name)
                                     .append("'"));
    }
}

DuckingDefinition read_rule(const TomlValue& table, std::span<const BusDefinition> buses,
                            Reporter& reporter) noexcept {
    DuckingDefinition rule;
    rule.when = BusDefinition::no_bus;
    rule.target = BusDefinition::no_bus;
    for (const TomlValue* key = table.first_child; key != nullptr; key = key->next) {
        if (key->key == "when") {
            rule.when = read_rule_bus(*key, buses, reporter);
        } else if (key->key == "target") {
            rule.target = read_rule_bus(*key, buses, reporter);
        } else if (key->key == "amount_db") {
            read_number(*key, 0.0, max_duck_db, "0 to 96", rule.amount_db, reporter);
        } else if (key->key == "attack_ms") {
            read_number(*key, 0.0, max_duck_ms, "0 to 10000", rule.attack_ms, reporter);
        } else if (key->key == "release_ms") {
            read_number(*key, 0.0, max_duck_ms, "0 to 10000", rule.release_ms, reporter);
        } else {
            reporter.unknown_key(*key);
        }
    }
    constexpr std::array<std::string_view, 3> needed_keys = {"when", "target", "amount_db"};
    for (const std::string_view needed : needed_keys) {
        if (table.find(needed) == nullptr) {
            reporter.error(table.position, MessageBuilder()
                                               .append("a ducking rule needs the key '")
                                               .append(needed)
                                               .append("'"));
        }
    }
    if (rule.when != BusDefinition::no_bus && rule.target != BusDefinition::no_bus) {
        check_rule_buses(rule, buses, table.position, reporter);
    }
    return rule;
}

// Reads the list of ducking rules, when the buses and their parents are
// known.
std::expected<void, Error> read_ducking(const TomlValue& list, MixDefinition& out,
                                        Reporter& reporter) noexcept {
    if (list.type != TomlType::array) {
        reporter.error(list.position, MessageBuilder().append(
                                          "'ducking' must be a list of tables: write [[ducking]]"));
        return {};
    }
    for (const TomlValue* table = list.first_child; table != nullptr; table = table->next) {
        if (table->type != TomlType::table) {
            reporter.error(table->position,
                           MessageBuilder().append("a ducking rule must be a table"));
            continue;
        }
        if (out.ducking.size() == max_ducking_rules) {
            reporter.error(table->position,
                           MessageBuilder().append("a mix can have at most 64 ducking rules"));
            break;
        }
        if (const std::expected<void, Error> added =
                out.ducking.push_back(read_rule(*table, out.buses.span(), reporter));
            !added) {
            return added;
        }
    }
    return {};
}

// A key of a bus, or of its reverb, that a snapshot can set.
struct SnapshotKey {
    std::string_view name;
    BusValue kind = BusValue::volume;
    double lowest = 0.0;
    double highest = 0.0;
    std::string_view range_text;
};

// A key that a bus has, but that a snapshot cannot change, and the rest of
// its error message.
struct FixedKey {
    std::string_view name;
    std::string_view hint;
};

// The bus of a snapshot that the reader is at.
struct SnapshotBus {
    std::uint32_t bus = 0;
    SnapshotDefinition* snapshot = nullptr;
};

// Reads the value of `key` for a bus of a snapshot into `out`, when it is one
// of `keys`. Gives an error for one of `fixed_keys`.
std::expected<void, Error> read_snapshot_value(const TomlValue& key, const SnapshotBus& place,
                                               std::span<const SnapshotKey> keys,
                                               std::span<const FixedKey> fixed_keys,
                                               MixDefinition& out, Reporter& reporter) noexcept {
    for (const SnapshotKey& known : keys) {
        if (key.key == known.name) {
            SnapshotValueDefinition value{.bus = place.bus, .kind = known.kind, .value = 0.0};
            read_number(key, known.lowest, known.highest, known.range_text, value.value, reporter);
            ++place.snapshot->value_count;
            return out.snapshot_values.push_back(value);
        }
    }
    for (const FixedKey& fixed : fixed_keys) {
        if (key.key == fixed.name) {
            reporter.error(key.key_position, MessageBuilder()
                                                 .append("a snapshot cannot change '")
                                                 .append(key.key)
                                                 .append("'")
                                                 .append(fixed.hint));
            return {};
        }
    }
    reporter.unknown_key(key);
    return {};
}

std::expected<void, Error> read_snapshot_reverb(const TomlValue& table, const SnapshotBus& place,
                                                MixDefinition& out, Reporter& reporter) noexcept {
    if (table.type != TomlType::table) {
        reporter.error(table.position, MessageBuilder().append("'reverb' must be a table"));
        return {};
    }
    if (!out.buses[place.bus].has_reverb) {
        reporter.error(table.position, MessageBuilder()
                                           .append("the bus '")
                                           .append(out.buses[place.bus].name)
                                           .append("' has no reverb for a snapshot to change"));
        return {};
    }
    constexpr std::array<SnapshotKey, 2> keys = {
        SnapshotKey{
            .name = "decay_seconds",
            .kind = BusValue::reverb_decay,
            .lowest = min_decay_seconds,
            .highest = max_decay_seconds,
            .range_text = "0.1 to 20",
        },
        SnapshotKey{
            .name = "damping",
            .kind = BusValue::reverb_damping,
            .lowest = 0.0,
            .highest = 1.0,
            .range_text = "0 to 1",
        },
    };
    constexpr std::string_view hint = ": fade between two buses with a reverb";
    constexpr std::array<FixedKey, 2> fixed_keys = {
        FixedKey{.name = "room_size", .hint = hint},
        FixedKey{.name = "pre_delay_ms", .hint = hint},
    };
    for (const TomlValue* key = table.first_child; key != nullptr; key = key->next) {
        if (const std::expected<void, Error> read =
                read_snapshot_value(*key, place, keys, fixed_keys, out, reporter);
            !read) {
            return read;
        }
    }
    return {};
}

// Reads the table [snapshot.NAME.bus.BUS].
std::expected<void, Error> read_snapshot_bus(const TomlValue& table, const SnapshotBus& place,
                                             double sample_rate, MixDefinition& out,
                                             Reporter& reporter) noexcept {
    const double max_cutoff = max_cutoff_hz(sample_rate);
    const std::array<SnapshotKey, 3> keys = {
        SnapshotKey{
            .name = "volume_db",
            .kind = BusValue::volume,
            .lowest = min_volume_db,
            .highest = max_volume_db,
            .range_text = "-96 to 24",
        },
        SnapshotKey{
            .name = "low_pass_hz",
            .kind = BusValue::low_pass,
            .lowest = min_cutoff_hz,
            .highest = max_cutoff,
            .range_text = cutoff_range,
        },
        SnapshotKey{
            .name = "high_pass_hz",
            .kind = BusValue::high_pass,
            .lowest = min_cutoff_hz,
            .highest = max_cutoff,
            .range_text = cutoff_range,
        },
    };
    constexpr std::array<FixedKey, 4> fixed_keys = {
        FixedKey{.name = "parent", .hint = ""},
        FixedKey{.name = "sends", .hint = ""},
        FixedKey{.name = "limiter", .hint = ""},
        FixedKey{.name = "effects", .hint = ""},
    };
    for (const TomlValue* key = table.first_child; key != nullptr; key = key->next) {
        const std::expected<void, Error> read =
            key->key == "reverb"
                ? read_snapshot_reverb(*key, place, out, reporter)
                : read_snapshot_value(*key, place, keys, fixed_keys, out, reporter);
        if (!read) {
            return read;
        }
    }
    return {};
}

// Reads the table [snapshot.NAME.bus], which has a table for each bus.
std::expected<void, Error> read_snapshot_buses(const TomlValue& table, double sample_rate,
                                               SnapshotDefinition& snapshot, MixDefinition& out,
                                               Reporter& reporter) noexcept {
    if (table.type != TomlType::table) {
        reporter.error(table.position, MessageBuilder().append("'bus' must be a table"));
        return {};
    }
    for (const TomlValue* key = table.first_child; key != nullptr; key = key->next) {
        if (key->type != TomlType::table) {
            reporter.error(
                key->position,
                MessageBuilder().append("the bus '").append(key->key).append("' must be a table"));
            continue;
        }
        const std::uint32_t bus = find_bus(out.buses.span(), key->key);
        if (bus == BusDefinition::no_bus) {
            reporter.error(key->key_position, MessageBuilder()
                                                  .append("unknown bus '")
                                                  .append(key->key)
                                                  .append("' in the snapshot '")
                                                  .append(snapshot.name)
                                                  .append("'"));
            continue;
        }
        if (const std::expected<void, Error> read = read_snapshot_bus(
                *key, SnapshotBus{.bus = bus, .snapshot = &snapshot}, sample_rate, out, reporter);
            !read) {
            return read;
        }
    }
    return {};
}

// Adds `snapshot` after the ones with its priority or a lower one.
std::expected<void, Error> insert_snapshot(const SnapshotDefinition& snapshot,
                                           MixDefinition& out) noexcept {
    if (const std::expected<void, Error> added = out.snapshots.push_back(snapshot); !added) {
        return added;
    }
    const std::span<SnapshotDefinition> all = out.snapshots.span();
    for (std::size_t place = all.size() - 1;
         place > 0 && all[place - 1].priority > all[place].priority; --place) {
        std::swap(all[place - 1], all[place]);
    }
    return {};
}

// Reads the tables [snapshot.NAME], when the buses are known.
std::expected<void, Error> read_snapshots(const TomlValue& tables, double sample_rate,
                                          MixDefinition& out, Reporter& reporter) noexcept {
    if (tables.type != TomlType::table) {
        reporter.error(tables.position, MessageBuilder().append(
                                            "'snapshot' must be a table: write [snapshot.NAME]"));
        return {};
    }
    for (const TomlValue* table = tables.first_child; table != nullptr; table = table->next) {
        if (table->type != TomlType::table) {
            reporter.error(table->position, MessageBuilder()
                                                .append("the snapshot '")
                                                .append(table->key)
                                                .append("' must be a table"));
            continue;
        }
        if (table->key.empty()) {
            reporter.error(table->key_position,
                           MessageBuilder().append("a snapshot name cannot be empty"));
            continue;
        }
        if (out.snapshots.size() == max_snapshots) {
            reporter.error(table->key_position,
                           MessageBuilder().append("a mix can have at most 64 snapshots"));
            break;
        }
        SnapshotDefinition snapshot{
            .name = table->key,
            .first_value = static_cast<std::uint32_t>(out.snapshot_values.size()),
        };
        for (const TomlValue* key = table->first_child; key != nullptr; key = key->next) {
            if (key->key == "fade_ms") {
                read_number(*key, 0.0, max_fade_ms, "0 to 60000", snapshot.fade_ms, reporter);
            } else if (key->key == "priority") {
                read_whole_number(*key, max_priority, "0 to 255", snapshot.priority, reporter);
            } else if (key->key != "bus") {
                reporter.unknown_key(*key);
            } else if (const std::expected<void, Error> read =
                           read_snapshot_buses(*key, sample_rate, snapshot, out, reporter);
                       !read) {
                return read;
            }
        }
        if (const std::expected<void, Error> added = insert_snapshot(snapshot, out); !added) {
            return added;
        }
    }
    return {};
}

// The sends of `bus`.
std::span<const SendDefinition> sends_of(const MixDefinition& mix,
                                         const BusDefinition& bus) noexcept {
    return mix.sends.span().subspan(bus.first_send, bus.send_count);
}

// Gives an error for each send whose signal comes back to the bus that sends
// it, through the parents and the sends of the buses.
void check_send_loops(const MixDefinition& mix, Reporter& reporter) noexcept {
    const std::span<const BusDefinition> buses = mix.buses.span();
    // For each bus, the buses that its signal reaches: first in one step,
    // then also through the buses with an index up to `middle` (the
    // algorithm of Warshall).
    std::array<BusSet, max_buses> reached_storage{};
    const std::span<BusSet> reached(reached_storage.data(), buses.size());
    for (std::size_t index = 0; index < buses.size(); ++index) {
        if (buses[index].parent != BusDefinition::no_bus) {
            insert(reached[index], buses[index].parent);
        }
        for (const SendDefinition& send : sends_of(mix, buses[index])) {
            insert(reached[index], send.target);
        }
    }
    for (std::uint32_t middle = 0; middle < buses.size(); ++middle) {
        const BusSet through = reached[middle];
        for (BusSet& from : reached) {
            if (contains(from, middle)) {
                std::ranges::transform(
                    from, through, from.begin(),
                    [](std::uint64_t left, std::uint64_t right) noexcept { return left | right; });
            }
        }
    }
    for (std::uint32_t index = 0; index < buses.size(); ++index) {
        for (const SendDefinition& send : sends_of(mix, buses[index])) {
            if (contains(reached[send.target], index)) {
                reporter.error(send.position, MessageBuilder()
                                                  .append("the send from '")
                                                  .append(buses[index].name)
                                                  .append("' to '")
                                                  .append(buses[send.target].name)
                                                  .append("' makes a loop"));
            }
        }
    }
}

// Sets the depth of each bus in `depths`: 1 for the master bus, 1 more for
// each level below it, or unknown_depth when its parents do not reach the
// master bus. Gives an error for each bus in a loop of parents.
void find_depths(std::span<const BusDefinition> buses, std::span<const TomlValue* const> tables,
                 std::span<std::uint32_t> depths, Reporter& reporter) noexcept {
    const std::size_t count = buses.size();
    for (std::size_t index = 0; index < count; ++index) {
        // A walk of `count` steps that does not reach the master bus is in
        // a loop, or comes to one.
        auto bus = static_cast<std::uint32_t>(index);
        std::uint32_t steps = 0;
        bool back_at_start = false;
        while (bus != 0 && bus != BusDefinition::no_bus && steps <= count) {
            bus = buses[bus].parent;
            ++steps;
            back_at_start = back_at_start || bus == index;
        }
        depths[index] = bus == 0 ? steps + 1 : unknown_depth;
        // A bus in a loop always has a parent key: the default parent is
        // the master bus.
        const TomlValue* parent = back_at_start ? tables[index]->find("parent") : nullptr;
        if (parent != nullptr) {
            reporter.error(parent->position, MessageBuilder()
                                                 .append("the parents of the bus '")
                                                 .append(buses[index].name)
                                                 .append("' make a loop"));
        }
    }
}

// Puts the master bus first, then each bus after its parent and the targets
// of its sends: by the most steps to the master bus, and in file order for
// the same steps. The parents and the sends make no loop.
std::expected<void, Error> sort_by_steps(MixDefinition& mix) noexcept {
    Array<BusDefinition>& buses = mix.buses;
    const std::size_t count = buses.size();
    if (const std::expected<void, Error> reserved = buses.reserve_more(count); !reserved) {
        return reserved;
    }
    // Each pass finds the steps of the buses that are one step farther, so
    // `count` passes find all of them.
    std::array<std::uint32_t, max_buses> steps_storage{};
    const std::span<std::uint32_t> steps(steps_storage.data(), count);
    bool changed = true;
    while (changed) {
        changed = false;
        for (std::size_t index = 1; index < count; ++index) {
            std::uint32_t most = steps[buses[index].parent];
            for (const SendDefinition& send : sends_of(mix, buses[index])) {
                most = std::max(most, steps[send.target]);
            }
            changed = changed || steps[index] != most + 1;
            steps[index] = most + 1;
        }
    }
    std::array<std::uint32_t, max_buses> new_index_storage{};
    const std::span<std::uint32_t> new_index(new_index_storage);
    for (std::uint32_t step = 0; step < count; ++step) {
        for (std::size_t index = 0; index < count; ++index) {
            if (steps[index] == step) {
                new_index[index] = static_cast<std::uint32_t>(buses.size() - count);
                buses.push_back_within_capacity(buses[index]);
            }
        }
    }
    const std::span<BusDefinition> all = buses.span();
    std::copy(all.begin() + static_cast<std::ptrdiff_t>(count), all.end(), all.begin());
    buses.truncate(count);
    for (BusDefinition& bus : buses.span()) {
        if (bus.parent != BusDefinition::no_bus) {
            bus.parent = new_index[bus.parent];
        }
    }
    for (SendDefinition& send : mix.sends.span()) {
        send.target = new_index[send.target];
    }
    for (DuckingDefinition& rule : mix.ducking.span()) {
        rule.when = new_index[rule.when];
        rule.target = new_index[rule.target];
    }
    for (SnapshotValueDefinition& value : mix.snapshot_values.span()) {
        value.bus = new_index[value.bus];
    }
    return {};
}

// Reads the tables of the `bus` table into `out`, in file order, with the
// master bus first. `tables` gets the TOML table of each bus.
std::expected<void, Error> read_buses(const TomlValue& bus_table, double sample_rate,
                                      std::span<EffectType* const> effect_types, MixDefinition& out,
                                      std::span<const TomlValue*, max_buses> tables,
                                      Reporter& reporter) noexcept {
    for (const TomlValue* table = bus_table.first_child; table != nullptr; table = table->next) {
        if (table->type != TomlType::table) {
            reporter.error(table->position, MessageBuilder()
                                                .append("the bus '")
                                                .append(table->key)
                                                .append("' must be a table"));
            continue;
        }
        if (table->key.empty()) {
            reporter.error(table->key_position,
                           MessageBuilder().append("a bus name cannot be empty"));
            continue;
        }
        const bool master = table->key == master_bus_name;
        if (!master && out.buses.size() == max_buses) {
            reporter.error(table->key_position,
                           MessageBuilder().append("a mix can have at most 256 buses"));
            break;
        }
        if (!master) {
            if (const std::expected<void, Error> added = out.buses.push_back(BusDefinition{
                    .name = table->key,
                    .position = table->key_position,
                    .parent = 0,
                });
                !added) {
                return added;
            }
        }
        const std::size_t index = master ? 0 : out.buses.size() - 1;
        BusDefinition& bus = out.buses[index];
        bus.position = table->key_position;
        tables[index] = table;
        if (const std::expected<void, Error> read =
                read_bus(*table, master, sample_rate, effect_types, bus, out, reporter);
            !read) {
            return read;
        }
    }
    return {};
}

} // namespace

std::expected<void, Error> read_mix_file(const TomlValue& root, double sample_rate,
                                         std::span<EffectType* const> effect_types,
                                         const DiagnosticSink& sink, MixDefinition& out) noexcept {
    Reporter reporter(sink);
    if (const std::expected<void, Error> added = out.buses.push_back(BusDefinition{
            .name = master_bus_name,
            .position = SourcePosition{.line = 0, .column = 0},
            .parent = BusDefinition::no_bus,
        });
        !added) {
        return added;
    }
    // The table of each bus. The master bus has none when the file does not
    // name it, and then no key reads it.
    std::array<const TomlValue*, max_buses> tables{};
    for (const TomlValue* key = root.first_child; key != nullptr; key = key->next) {
        if (key->key == "ducking" || key->key == "snapshot") {
            // They name buses, so they wait for all of them.
            continue;
        }
        if (key->key != "bus") {
            reporter.unknown_key(*key);
            continue;
        }
        if (key->type != TomlType::table) {
            reporter.error(key->position, MessageBuilder().append("'bus' must be a table"));
            continue;
        }
        if (const std::expected<void, Error> read =
                read_buses(*key, sample_rate, effect_types, out, tables, reporter);
            !read) {
            return read;
        }
    }
    const std::span<const TomlValue* const> bus_tables(tables.data(), out.buses.size());
    read_parents(out.buses.span(), bus_tables, reporter);
    std::array<std::uint32_t, max_buses> depths{};
    const std::span<std::uint32_t> bus_depths(depths.data(), out.buses.size());
    find_depths(out.buses.span(), bus_tables, bus_depths, reporter);
    for (std::size_t index = 0; index < bus_depths.size(); ++index) {
        if (bus_depths[index] == max_bus_depth + 1) {
            reporter.error(out.buses[index].position, MessageBuilder()
                                                          .append("the bus '")
                                                          .append(out.buses[index].name)
                                                          .append("' is more than 16 levels deep"));
        }
    }
    if (const std::expected<void, Error> read = read_sends(out, bus_tables, reporter); !read) {
        return read;
    }
    check_send_loops(out, reporter);
    if (const TomlValue* ducking = root.find("ducking"); ducking != nullptr) {
        if (const std::expected<void, Error> read = read_ducking(*ducking, out, reporter); !read) {
            return read;
        }
    }
    if (const TomlValue* snapshots = root.find("snapshot"); snapshots != nullptr) {
        if (const std::expected<void, Error> read =
                read_snapshots(*snapshots, sample_rate, out, reporter);
            !read) {
            return read;
        }
    }
    if (reporter.failed()) {
        return std::unexpected(Error::invalid_file);
    }
    return sort_by_steps(out);
}

} // namespace rakit::audio::data
