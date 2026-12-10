#pragma once

#include "core/utf8.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace rakit::audio {

enum class Severity : std::uint8_t {
    // The library continues, but the result can be different from what the
    // author wants.
    warning,
    // The library cannot use the file.
    error,
};

// A place in a source file. Line and column start at 1. The column counts
// Unicode code points, as a text editor shows them.
struct SourcePosition {
    std::uint32_t line;
    std::uint32_t column;
};

struct Diagnostic {
    Severity severity;
    SourcePosition position;
    std::string_view message;
};

// Gets the warnings and errors of a parser. The message text is valid only
// during the call.
class DiagnosticSink {
  public:
    using ReportFunction = void (*)(void* user_data, const Diagnostic& diagnostic) noexcept;

    DiagnosticSink(ReportFunction report_function, void* user_data) noexcept
        : report_(report_function), user_data_(user_data) {}

    // A sink that drops each diagnostic, for work that already gave its
    // diagnostics once.
    static DiagnosticSink none() noexcept { return {&drop, nullptr}; }

    void report(Severity severity, SourcePosition position,
                std::string_view message) const noexcept {
        report_(user_data_,
                Diagnostic{.severity = severity, .position = position, .message = message});
    }

  private:
    static void drop(void* /*user_data*/, const Diagnostic& /*diagnostic*/) noexcept {}

    ReportFunction report_;
    void* user_data_;
};

// Makes a message from parts, with no heap memory. Text from a source file
// can hold control characters, which would not show (or would act, such as an
// escape sequence) in the log of a host, so each one becomes its code point,
// such as U+001B. A message that is too long is cut at the end, before a code
// point, so that it stays UTF-8.
class MessageBuilder {
  public:
    MessageBuilder& append(std::string_view text) noexcept {
        std::size_t offset = 0;
        while (offset < text.size()) {
            const std::size_t length = utf8_form_length(text, offset);
            const std::string_view unit = text.substr(offset, length);
            const unsigned control = control_code(unit);
            const std::size_t needed = control == no_control ? unit.size() : code_name_size;
            if (needed > text_.size() - size_) {
                break;
            }
            if (control == no_control) {
                unit.copy(text_.data() + size_, unit.size());
            } else {
                write_code_name(control);
            }
            size_ += needed;
            offset += length;
        }
        return *this;
    }

    [[nodiscard]] std::string_view view() const noexcept { return {text_.data(), size_}; }

  private:
    static constexpr std::size_t capacity = 256;
    static constexpr unsigned no_control = 0xFFFFU;
    // The size of a code point name such as "U+001B".
    static constexpr std::size_t code_name_size = 6;

    // The code point of a control character (C0, DEL or C1), or no_control.
    static unsigned control_code(std::string_view unit) noexcept {
        constexpr unsigned first_printable = 0x20U;
        constexpr unsigned delete_code = 0x7FU;
        // C1 controls U+0080 to U+009F are 0xC2 0x80 to 0xC2 0x9F in UTF-8.
        constexpr unsigned c1_lead = 0xC2U;
        constexpr unsigned c1_last = 0x9FU;
        const auto first = static_cast<unsigned char>(unit[0]);
        if (unit.size() == 1 && (first < first_printable || first == delete_code)) {
            return first;
        }
        if (unit.size() == 2 && first == c1_lead &&
            static_cast<unsigned char>(unit[1]) <= c1_last) {
            return static_cast<unsigned char>(unit[1]);
        }
        return no_control;
    }

    void write_code_name(unsigned code) noexcept {
        constexpr std::string_view hex_digits = "0123456789ABCDEF";
        constexpr unsigned nibble_bits = 4;
        constexpr unsigned nibble_mask = 0xFU;
        const std::array<char, code_name_size> name = {
            'U', '+', '0', '0', hex_digits[code >> nibble_bits], hex_digits[code & nibble_mask],
        };
        std::string_view(name.data(), name.size()).copy(text_.data() + size_, name.size());
    }

    std::array<char, capacity> text_{};
    std::size_t size_ = 0;
};

} // namespace rakit::audio
