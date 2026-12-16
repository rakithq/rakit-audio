#include "data/mix_reader.hpp"

#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/effects.hpp"
#include "core/error.hpp"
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

namespace rakit::audio::data {
namespace {

constexpr double min_volume_db = -96.0;
constexpr double max_volume_db = 24.0;
constexpr double min_ceiling_db = -60.0;
constexpr double max_ceiling_db = 0.0;
constexpr double min_release_ms = 1.0;
constexpr double max_release_ms = 10000.0;
constexpr double max_duck_db = 96.0;
constexpr double max_duck_ms = 10000.0;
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

// Reads the keys of the table of one bus, except the parent name and the
// sends, which read_parents() and read_sends() read when all buses are known.
void read_bus(const TomlValue& table, bool master, double sample_rate, BusDefinition& bus,
              MixDefinition& out, Reporter& reporter) noexcept {
    const double max_cutoff = max_cutoff_hz(sample_rate);
    constexpr std::string_view cutoff_range = "10 to 0.45 times the sample rate";
    for (const TomlValue* key = table.first_child; key != nullptr; key = key->next) {
        if (key->key == "parent") {
            if (master) {
                reporter.error(key->position,
                               MessageBuilder().append("the master bus has no parent"));
            } else if (key->type != TomlType::string) {
                reporter.error(key->position,
                               MessageBuilder().append("'parent' must be the name of a bus"));
            }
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
            if (master) {
                reporter.error(key->position,
                               MessageBuilder().append("the master bus cannot have sends"));
            } else if (key->type != TomlType::table) {
                reporter.error(key->position, MessageBuilder().append("'sends' must be a table"));
            }
        } else {
            reporter.unknown_key(*key);
        }
    }
}

// The index of the bus with `name` in `buses`, or no_parent.
std::uint32_t find_bus(std::span<const BusDefinition> buses, std::string_view name) noexcept {
    for (std::size_t index = 0; index < buses.size(); ++index) {
        if (buses[index].name == name) {
            return static_cast<std::uint32_t>(index);
        }
    }
    return BusDefinition::no_parent;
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
            if (buses[index].parent == BusDefinition::no_parent) {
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
            if (send.target == BusDefinition::no_parent) {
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

// The bus that `value` names in a ducking rule, or no_parent after an error.
std::uint32_t read_rule_bus(const TomlValue& value, std::span<const BusDefinition> buses,
                            Reporter& reporter) noexcept {
    if (value.type != TomlType::string) {
        reporter.error(value.position, MessageBuilder().append("'").append(value.key).append(
                                           "' must be the name of a bus"));
        return BusDefinition::no_parent;
    }
    const std::uint32_t bus = find_bus(buses, value.string);
    if (bus == BusDefinition::no_parent) {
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
        if (bus == above || bus == BusDefinition::no_parent) {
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
    rule.when = BusDefinition::no_parent;
    rule.target = BusDefinition::no_parent;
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
    if (rule.when != BusDefinition::no_parent && rule.target != BusDefinition::no_parent) {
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
        if (buses[index].parent != BusDefinition::no_parent) {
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
            if (send.target == index || contains(reached[send.target], index)) {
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
        while (bus != 0 && bus != BusDefinition::no_parent && steps <= count) {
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
        if (bus.parent != BusDefinition::no_parent) {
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
    return {};
}

// Reads the tables of the `bus` table into `out`, in file order, with the
// master bus first. `tables` gets the TOML table of each bus.
std::expected<void, Error> read_buses(const TomlValue& bus_table, double sample_rate,
                                      MixDefinition& out,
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
        read_bus(*table, master, sample_rate, bus, out, reporter);
    }
    return {};
}

} // namespace

std::expected<void, Error> read_mix_file(const TomlValue& root, double sample_rate,
                                         const DiagnosticSink& sink, MixDefinition& out) noexcept {
    Reporter reporter(sink);
    if (const std::expected<void, Error> added = out.buses.push_back(BusDefinition{
            .name = master_bus_name,
            .position = SourcePosition{.line = 0, .column = 0},
            .parent = BusDefinition::no_parent,
        });
        !added) {
        return added;
    }
    // The table of each bus. The master bus has none when the file does not
    // name it, and then no key reads it.
    std::array<const TomlValue*, max_buses> tables{};
    for (const TomlValue* key = root.first_child; key != nullptr; key = key->next) {
        if (key->key == "ducking") {
            // The rules name buses, so they wait for all of them.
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
                read_buses(*key, sample_rate, out, tables, reporter);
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
    if (reporter.failed()) {
        return std::unexpected(Error::invalid_file);
    }
    return sort_by_steps(out);
}

} // namespace rakit::audio::data
