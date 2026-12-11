// Parts that the readers of the data module share: a reporter of
// diagnostics, and the numbers of TOML values.
#pragma once

#include "core/diagnostics.hpp"
#include "data/toml.hpp"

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

} // namespace rakit::audio::data
