// Parts that the readers of the data module share: a reporter of
// diagnostics, and the numbers and the names of TOML values.
#pragma once

#include "core/diagnostics.hpp"
#include "data/toml.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>

namespace rakit::audio::data {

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

// The value of a TOML integer or float as a double. Gives false for another
// type.
inline bool number_value(const TomlValue& value, double& out) noexcept {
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

// Reads a number from `lowest` to `highest` into `out`. On another value, gives
// the error "'KEY' must be a number from RANGE_TEXT".
inline void read_number(const TomlValue& value, double lowest, double highest,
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

// Reads a whole number from `lowest` to `highest`. On another value, gives the
// error "'KEY' must be a whole number from RANGE_TEXT" and false.
inline bool read_whole_number(const TomlValue& value, std::uint32_t lowest, std::uint32_t highest,
                              std::string_view range_text, std::uint32_t& out,
                              Reporter& reporter) noexcept {
    if (value.type != TomlType::integer || std::cmp_less(value.integer, lowest) ||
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

// Reads a number of seconds, 0 or more.
inline void read_seconds(const TomlValue& value, double& out, Reporter& reporter) noexcept {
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

// Reads true or false.
inline void read_bool(const TomlValue& value, bool& out, Reporter& reporter) noexcept {
    if (value.type != TomlType::boolean) {
        reporter.error(value.position, MessageBuilder().append("'").append(value.key).append(
                                           "' must be true or false"));
        return;
    }
    out = value.boolean;
}

} // namespace rakit::audio::data
