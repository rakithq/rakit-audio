#include "data/sound_keys.hpp"

#include "core/diagnostics.hpp"
#include "data/reader_support.hpp"
#include "data/toml.hpp"

#include <array>
#include <string_view>

namespace rakit::audio::data {

void read_load(const TomlValue& load, LoadMode& mode, Reporter& reporter) noexcept {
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
        for (const Mode& named : modes) {
            if (load.string == named.name) {
                mode = named.mode;
                return;
            }
        }
    }
    reporter.error(load.position, MessageBuilder().append(
                                      R"('load' must be "compressed", "decoded" or "stream")"));
}

void read_bus(const TomlValue& bus, std::string_view owner, std::string_view& name,
              SourcePosition& position, Reporter& reporter) noexcept {
    if (bus.type != TomlType::string) {
        reporter.error(bus.position, MessageBuilder().append("'bus' must be a string"));
        return;
    }
    if (bus.string.empty()) {
        // An empty name is in no mix: the sound plays on the master bus, as
        // with each name that is not in the mix.
        reporter.warning(bus.position, MessageBuilder()
                                           .append("the bus name is empty; the ")
                                           .append(owner)
                                           .append(" plays on the master bus"));
        return;
    }
    name = bus.string;
    position = bus.position;
}

} // namespace rakit::audio::data
