#include "data/mix_reader.hpp"

#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/effects.hpp"
#include "core/error.hpp"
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
// The depth of a bus whose parents do not reach the master bus.
constexpr std::uint32_t unknown_depth = 0;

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

// Reads the keys of the table of one bus, except the parent name, which
// read_parents() reads when all buses are known.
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

// Puts the master bus first, then each bus after its parent: by depth, and
// in file order at each depth.
std::expected<void, Error> sort_by_depth(Array<BusDefinition>& buses,
                                         std::span<const std::uint32_t> depths) noexcept {
    const std::size_t count = buses.size();
    if (const std::expected<void, Error> reserved = buses.reserve_more(count); !reserved) {
        return reserved;
    }
    std::array<std::uint32_t, max_buses> new_index_storage{};
    const std::span<std::uint32_t> new_index(new_index_storage);
    for (std::uint32_t depth = 1; depth <= max_bus_depth; ++depth) {
        for (std::size_t index = 0; index < count; ++index) {
            if (depths[index] == depth) {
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
    if (reporter.failed()) {
        return std::unexpected(Error::invalid_file);
    }
    return sort_by_depth(out.buses, bus_depths);
}

} // namespace rakit::audio::data
