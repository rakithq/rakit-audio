// The TOML parser of the data module: TOML 1.1 text in, a tree of values out
// (docs/adr/0007-event-and-mix-data-in-toml.md). Date and time values are not
// supported: they give an error.
#pragma once

#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>

namespace rakit::audio::data {

enum class TomlType : std::uint8_t {
    string,
    integer,
    floating,
    boolean,
    array,
    table,
};

// How a table or an array came to exist. TOML lets a table get keys only from
// the place that defines it, so the parser must know this.
enum class TomlOrigin : std::uint8_t {
    // A value, or an array or inline table written as a value: closed.
    value,
    // A table that a header or a dotted key names on its way to a deeper
    // table. A header can define it later.
    implicit,
    // A table from a [header], or an element of an array of tables.
    header,
    // A table that a dotted key made (a.b = 1 makes table a).
    dotted,
    // An array from [[headers]]: each header adds a table.
    array_of_tables,
};

// One value of a TOML document. A table holds its keys as children, each with
// its key. An array holds its items as children, with no key.
struct TomlValue {
    TomlType type = TomlType::table;
    TomlOrigin origin = TomlOrigin::value;
    // Where the value starts. For a table from a header: where the header
    // starts.
    SourcePosition position{};
    // The key of this value in its table, or empty in an array.
    std::string_view key;
    SourcePosition key_position{};
    std::string_view string;
    std::int64_t integer = 0;
    double floating = 0.0;
    bool boolean = false;
    TomlValue* first_child = nullptr;
    TomlValue* last_child = nullptr;
    TomlValue* next = nullptr;

    // The child of a table with `name` as its key, or null.
    [[nodiscard]] const TomlValue* find(std::string_view name) const noexcept;
};

// Why a parse failed: Error::out_of_memory, or Error::invalid_file with the
// position and the message of the first problem in the text.
struct TomlFailure {
    Error error = Error::invalid_file;
    SourcePosition position{};
    MessageBuilder message;
};

// A block of the memory of a document.
struct TomlChunk;

// A parsed TOML document. It owns the memory of all its values.
class TomlDocument {
  public:
    // Parses `text`. The values do not point into `text`, so the caller can
    // release the text after the parse. All memory comes from `allocator`
    // with `tag`.
    [[nodiscard]] static std::expected<TomlDocument, TomlFailure>
    parse(std::string_view text, const HostAllocator& allocator, rkau_memory_tag tag) noexcept;

    TomlDocument(TomlDocument&& other) noexcept;
    TomlDocument& operator=(TomlDocument&& other) noexcept;
    TomlDocument(const TomlDocument&) = delete;
    TomlDocument& operator=(const TomlDocument&) = delete;
    ~TomlDocument();

    // The root table.
    [[nodiscard]] const TomlValue& root() const noexcept { return *root_; }

  private:
    TomlDocument(const HostAllocator& allocator, rkau_memory_tag tag) noexcept
        : allocator_(allocator), tag_(tag) {}

    [[nodiscard]] std::expected<void*, Error> allocate(std::size_t size,
                                                       std::size_t alignment) noexcept;
    void release() noexcept;

    friend class TomlParser;

    HostAllocator allocator_;
    rkau_memory_tag tag_;
    TomlChunk* chunks_ = nullptr;
    std::size_t used_ = 0;
    TomlValue* root_ = nullptr;
};

} // namespace rakit::audio::data
