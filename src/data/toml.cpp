#include "data/toml.hpp"

#include "core/compiler.hpp"
#include "core/decimal.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/utf8.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <limits>
#include <new> // IWYU pragma: keep (placement new of values)
#include <span>
#include <string_view>
#include <utility>

namespace rakit::audio::data {

// The header of a block of document memory. The bytes follow it.
struct TomlChunk {
    TomlChunk* next;
    // The size of the block in units, with this header.
    std::size_t units;
};

namespace {

// The memory of a document comes in blocks of 8-byte units, so that each
// value in it is aligned.
using Unit = std::uint64_t;
constexpr std::size_t unit_size = sizeof(Unit);
constexpr std::size_t header_units = (sizeof(TomlChunk) + unit_size - 1) / unit_size;
constexpr std::size_t chunk_bytes = 4096;

// Limits that keep the parser on a small stack.
constexpr std::size_t max_key_parts = 64;
constexpr int max_depth = 64;

constexpr char first_printable = 0x20;
constexpr char delete_character = 0x7F;

bool is_control(char character) noexcept {
    return (character >= 0 && character < first_printable && character != '\t') ||
           character == delete_character;
}

bool is_bare_key_character(char character) noexcept {
    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
           (character >= '0' && character <= '9') || character == '_' || character == '-';
}

bool is_decimal_digit(char character) noexcept {
    return character >= '0' && character <= '9';
}

// The value of a digit in `base` (2, 8, 10 or 16), or -1.
int digit_value(char character, int base) noexcept {
    constexpr int ten = 10;
    int value = -1;
    if (character >= '0' && character <= '9') {
        value = character - '0';
    } else if (character >= 'a' && character <= 'f') {
        value = character - 'a' + ten;
    } else if (character >= 'A' && character <= 'F') {
        value = character - 'A' + ten;
    }
    return value < base ? value : -1;
}

// The characters that end a value that is not a string, array or table.
bool ends_bare_value(char character) noexcept {
    return character == ' ' || character == '\t' || character == '\n' || character == '\r' ||
           character == ',' || character == ']' || character == '}' || character == '#';
}

struct KeyPart {
    std::string_view name;
    SourcePosition position;
};

// The parts of a key, such as a, b and c of a.b.c.
class Key {
  public:
    void clear() noexcept { count_ = 0; }

    // Gives false when the key has max_key_parts already.
    bool add(const KeyPart& part) noexcept {
        if (count_ == parts_.size()) {
            return false;
        }
        const std::span<KeyPart> parts(parts_);
        parts[count_] = part;
        ++count_;
        return true;
    }

    // All parts but the last: the tables on the way to the last part.
    [[nodiscard]] std::span<const KeyPart> path() const noexcept {
        return std::span(parts_).first(count_ - 1);
    }
    [[nodiscard]] const KeyPart& last() const noexcept { return std::span(parts_)[count_ - 1]; }

  private:
    std::array<KeyPart, max_key_parts> parts_{};
    std::size_t count_ = 0;
};

} // namespace

const TomlValue* TomlValue::find(std::string_view name) const noexcept {
    for (const TomlValue* child = first_child; child != nullptr; child = child->next) {
        if (child->key == name) {
            return child;
        }
    }
    return nullptr;
}

// Reads TOML text into a document. Each parse function moves the cursor past
// what it read. On failure, it keeps the position and the message of the
// problem in failure_.
class TomlParser {
  public:
    TomlParser(std::string_view text, TomlDocument& document) noexcept
        : text_(text), document_(&document) {}
    ~TomlParser() { release_key_index(key_slots_); }
    TomlParser(const TomlParser&) = delete;
    TomlParser& operator=(const TomlParser&) = delete;
    TomlParser(TomlParser&&) = delete;
    TomlParser& operator=(TomlParser&&) = delete;

    std::expected<void, Error> parse() noexcept {
        if (const std::size_t bad = first_invalid_utf8(text_); bad != std::string_view::npos) {
            while (offset_ < bad) {
                advance();
            }
            return fail(position(), MessageBuilder().append("the file is not valid UTF-8"));
        }
        const std::expected<TomlValue*, Error> root =
            new_value(TomlType::table, TomlOrigin::header, position());
        if (!root) {
            return std::unexpected(root.error());
        }
        document_->root_ = *root;
        current_ = *root;
        // A UTF-8 byte order mark at the start, as some editors write it.
        if (text_.starts_with("\xEF\xBB\xBF")) {
            offset_ = 3;
        }
        while (true) {
            skip_blank();
            if (at_end()) {
                return {};
            }
            const char character = peek();
            std::expected<void, Error> line;
            if (character == '#') {
                line = skip_comment();
            } else if (character == '\n' || character == '\r') {
                line = read_newline();
            } else if (character == '[') {
                line = parse_header();
                if (line) {
                    line = end_of_line();
                }
            } else {
                line = parse_key_value(*current_, 0);
                if (line) {
                    line = end_of_line();
                }
            }
            if (!line) {
                return line;
            }
        }
    }

    [[nodiscard]] TomlFailure failure(Error error) const noexcept {
        if (error != Error::invalid_file) {
            return TomlFailure{.error = error, .position = {}, .message = {}};
        }
        return failure_;
    }

  private:
    // ------------------------------------------------------------------
    // Cursor

    [[nodiscard]] bool at_end() const noexcept { return offset_ >= text_.size(); }

    // The character `ahead` places after the cursor, or 0 past the end.
    [[nodiscard]] char peek(std::size_t ahead = 0) const noexcept {
        return offset_ + ahead < text_.size() ? text_[offset_ + ahead] : '\0';
    }

    [[nodiscard]] SourcePosition position() const noexcept {
        return SourcePosition{.line = line_, .column = column_};
    }

    void advance() noexcept {
        const char character = text_[offset_];
        ++offset_;
        if (character == '\n') {
            ++line_;
            column_ = 1;
        } else if (!is_utf8_continuation_byte(character)) {
            ++column_;
        }
    }

    void advance(std::size_t count) noexcept {
        for (std::size_t index = 0; index < count; ++index) {
            advance();
        }
    }

    RAKIT_AUDIO_NOINLINE std::unexpected<Error> fail(SourcePosition where,
                                                     const MessageBuilder& message) noexcept {
        failure_ = TomlFailure{.error = Error::invalid_file, .position = where, .message = message};
        return std::unexpected(Error::invalid_file);
    }

    std::unexpected<Error> fail_here(std::string_view message) noexcept {
        return fail_at(position(), message);
    }

    // The message builder is made here, not in the frame of the caller,
    // because some callers are on the stack once for each nesting level.
    RAKIT_AUDIO_NOINLINE std::unexpected<Error> fail_at(SourcePosition where,
                                                        std::string_view message) noexcept {
        return fail(where, MessageBuilder().append(message));
    }

    // ------------------------------------------------------------------
    // Memory

    std::expected<TomlValue*, Error> new_value(TomlType type, TomlOrigin origin,
                                               SourcePosition where) noexcept {
        const std::expected<void*, Error> memory =
            document_->allocate(sizeof(TomlValue), alignof(TomlValue));
        if (!memory) {
            return std::unexpected(memory.error());
        }
        auto* value = ::new (*memory) TomlValue();
        value->type = type;
        value->origin = origin;
        value->position = where;
        return value;
    }

    std::expected<char*, Error> new_text(std::size_t size) noexcept {
        const std::expected<void*, Error> memory = document_->allocate(size, 1);
        if (!memory) {
            return std::unexpected(memory.error());
        }
        return static_cast<char*>(*memory);
    }

    static void append_child(TomlValue& parent, TomlValue& child) noexcept {
        if (parent.last_child == nullptr) {
            parent.first_child = &child;
        } else {
            parent.last_child->next = &child;
        }
        parent.last_child = &child;
    }

    // The child of `table` with the key `name`, or null. The key index
    // makes this cost the same for each key, also in a table with many keys.
    [[nodiscard]] TomlValue* find_child(const TomlValue& table,
                                        std::string_view name) const noexcept {
        if (key_slots_.empty()) {
            return nullptr;
        }
        for (std::size_t index = slot_of(&table, name);; index = (index + 1) & slot_mask()) {
            const KeySlot& slot = key_slots_[index];
            if (slot.child == nullptr) {
                return nullptr;
            }
            if (slot.table == &table && slot.child->key == name) {
                return slot.child;
            }
        }
    }

    // Adds `child`, which has its key, at the end of `table`.
    RAKIT_AUDIO_NOINLINE std::expected<void, Error> add_to_table(TomlValue& table,
                                                                 TomlValue& child) noexcept {
        // At most half of the slots are in use, so that a search ends soon.
        if ((key_count_ + 1) * 2 > key_slots_.size()) {
            constexpr std::size_t first_slot_count = 64;
            const std::expected<void, Error> grown =
                rebuild_key_index(std::max(first_slot_count, key_slots_.size() * 2));
            if (!grown) {
                return grown;
            }
        }
        insert_key(KeySlot{.table = &table, .child = &child});
        ++key_count_;
        append_child(table, child);
        return {};
    }

    // ------------------------------------------------------------------
    // Key index: an open-addressing hash set of (table, key) pairs for all
    // tables of the document. Its memory is released after the parse.

    struct KeySlot {
        const TomlValue* table = nullptr;
        TomlValue* child = nullptr;
    };

    [[nodiscard]] std::size_t slot_mask() const noexcept { return key_slots_.size() - 1; }

    [[nodiscard]] std::size_t slot_of(const TomlValue* table,
                                      std::string_view name) const noexcept {
        // FNV-1a over the key, then the address of the table, then the
        // SplitMix64 finalizer, so that similar keys spread over all slots.
        constexpr std::uint64_t fnv_offset = 0xCBF29CE484222325U;
        constexpr std::uint64_t fnv_prime = 0x100000001B3U;
        constexpr std::uint64_t mix_1 = 0xBF58476D1CE4E5B9U;
        constexpr std::uint64_t mix_2 = 0x94D049BB133111EBU;
        constexpr unsigned shift_1 = 30;
        constexpr unsigned shift_2 = 27;
        constexpr unsigned shift_3 = 31;
        std::uint64_t hash = fnv_offset;
        for (const char character : name) {
            hash = (hash ^ static_cast<unsigned char>(character)) * fnv_prime;
        }
        hash ^= static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(table));
        hash = (hash ^ (hash >> shift_1)) * mix_1;
        hash = (hash ^ (hash >> shift_2)) * mix_2;
        hash ^= hash >> shift_3;
        return static_cast<std::size_t>(hash) & slot_mask();
    }

    void insert_key(const KeySlot& key) noexcept {
        std::size_t index = slot_of(key.table, key.child->key);
        while (key_slots_[index].child != nullptr) {
            index = (index + 1) & slot_mask();
        }
        key_slots_[index] = key;
    }

    std::expected<void, Error> rebuild_key_index(std::size_t slot_count) noexcept {
        const std::expected<KeySlot*, Error> memory =
            document_->allocator_.allocate_array<KeySlot>(slot_count, document_->tag_);
        if (!memory) {
            return std::unexpected(memory.error());
        }
        const std::span<KeySlot> old_slots = key_slots_;
        key_slots_ = std::span(*memory, slot_count);
        std::ranges::fill(key_slots_, KeySlot{});
        for (const KeySlot& slot : old_slots) {
            if (slot.child != nullptr) {
                insert_key(slot);
            }
        }
        release_key_index(old_slots);
        return {};
    }

    void release_key_index(std::span<KeySlot> slots) const noexcept {
        if (!slots.empty()) {
            document_->allocator_.deallocate_array(slots.data(), slots.size(), document_->tag_);
        }
    }

    // ------------------------------------------------------------------
    // White space, comments and lines

    void skip_blank() noexcept {
        while (!at_end() && (peek() == ' ' || peek() == '\t')) {
            advance();
        }
    }

    // Skips a comment up to the new line at its end.
    std::expected<void, Error> skip_comment() noexcept {
        advance();
        while (!at_end() && peek() != '\n') {
            if (peek() == '\r' && peek(1) == '\n') {
                return {};
            }
            if (is_control(peek())) {
                return fail_here("a comment cannot have a control character");
            }
            advance();
        }
        return {};
    }

    std::expected<void, Error> read_newline() noexcept {
        if (peek() == '\n') {
            advance();
            return {};
        }
        if (peek() == '\r' && peek(1) == '\n') {
            advance(2);
            return {};
        }
        return fail_here("a carriage return must come before a line feed");
    }

    // Skips white space, comments and new lines, as arrays and inline
    // tables allow between their parts.
    std::expected<void, Error> skip_blank_lines() noexcept {
        while (true) {
            skip_blank();
            if (at_end()) {
                return {};
            }
            std::expected<void, Error> skipped;
            if (peek() == '#') {
                skipped = skip_comment();
            } else if (peek() == '\n' || peek() == '\r') {
                skipped = read_newline();
            } else {
                return {};
            }
            if (!skipped) {
                return skipped;
            }
        }
    }

    // After a key-value pair or a header, only a comment can come before the
    // new line.
    std::expected<void, Error> end_of_line() noexcept {
        skip_blank();
        if (at_end()) {
            return {};
        }
        if (peek() == '#') {
            if (const std::expected<void, Error> skipped = skip_comment(); !skipped) {
                return skipped;
            }
            if (at_end()) {
                return {};
            }
        }
        if (peek() != '\n' && peek() != '\r') {
            return fail_here("expected a new line here");
        }
        return read_newline();
    }

    // ------------------------------------------------------------------
    // Keys

    std::expected<void, Error> parse_key(Key& key) noexcept {
        while (true) {
            skip_blank();
            const SourcePosition start = position();
            std::expected<std::string_view, Error> name;
            if (peek() == '"' || peek() == '\'') {
                if (peek(1) == peek() && peek(2) == peek()) {
                    return fail_here("a key cannot be a multi-line string");
                }
                name = peek() == '"' ? parse_basic_string() : parse_literal_string();
            } else if (!at_end() && is_bare_key_character(peek())) {
                const std::size_t first = offset_;
                while (!at_end() && is_bare_key_character(peek())) {
                    advance();
                }
                name = copy_text(text_.substr(first, offset_ - first));
            } else {
                return fail_here("expected a key");
            }
            if (!name) {
                return std::unexpected(name.error());
            }
            if (!key.add(KeyPart{.name = *name, .position = start})) {
                return fail(start, MessageBuilder().append("a key can have at most 64 parts"));
            }
            skip_blank();
            if (peek() != '.') {
                return {};
            }
            advance();
        }
    }

    // `key = value` into `table`.
    // NOLINTNEXTLINE(misc-no-recursion): parse_value() limits the depth to max_depth.
    std::expected<void, Error> parse_key_value(TomlValue& table, int depth) noexcept {
        const std::expected<KeyTarget, Error> target = parse_key_and_equals(table);
        if (!target) {
            return std::unexpected(target.error());
        }
        const std::expected<TomlValue*, Error> value = parse_value(depth);
        if (!value) {
            return std::unexpected(value.error());
        }
        (*value)->key = target->last.name;
        (*value)->key_position = target->last.position;
        return add_to_table(*target->table, **value);
    }

    // The table that gets the value of a key-value pair, and the last part
    // of its key.
    struct KeyTarget {
        TomlValue* table;
        KeyPart last;
    };

    // Reads `key =` and finds the table that gets the value. It is not
    // inline, and the key is a member, so that the work memory of this part
    // is not on the stack once for each level of nested inline tables.
    RAKIT_AUDIO_NOINLINE std::expected<KeyTarget, Error>
    parse_key_and_equals(TomlValue& table) noexcept {
        Key& key = key_;
        key.clear();
        if (const std::expected<void, Error> parsed = parse_key(key); !parsed) {
            return std::unexpected(parsed.error());
        }
        if (peek() != '=') {
            return fail_here("expected '=' after the key");
        }
        advance();
        skip_blank();
        const std::expected<TomlValue*, Error> target = resolve_dotted_key(table, key);
        if (!target) {
            return std::unexpected(target.error());
        }
        return KeyTarget{.table = *target, .last = key.last()};
    }

    // A new table with the name of `part` in `parent`.
    std::expected<TomlValue*, Error> add_table(TomlValue& parent, const KeyPart& part,
                                               TomlOrigin origin, SourcePosition where) noexcept {
        const std::expected<TomlValue*, Error> table = new_value(TomlType::table, origin, where);
        if (!table) {
            return table;
        }
        (*table)->key = part.name;
        (*table)->key_position = part.position;
        if (const std::expected<void, Error> added = add_to_table(parent, **table); !added) {
            return std::unexpected(added.error());
        }
        return table;
    }

    RAKIT_AUDIO_NOINLINE std::unexpected<Error>
    fail_with_name(const KeyPart& part, std::string_view before, std::string_view after) noexcept {
        return fail(part.position, MessageBuilder().append(before).append(part.name).append(after));
    }

    // The table that gets the last part of a dotted key. It makes the tables
    // of the other parts, and checks that the last part is new.
    std::expected<TomlValue*, Error> resolve_dotted_key(TomlValue& table, const Key& key) noexcept {
        TomlValue* parent = &table;
        for (const KeyPart& part : key.path()) {
            TomlValue* child = find_child(*parent, part.name);
            if (child == nullptr) {
                const std::expected<TomlValue*, Error> made =
                    add_table(*parent, part, TomlOrigin::dotted, part.position);
                if (!made) {
                    return made;
                }
                child = *made;
            } else if (child->type != TomlType::table) {
                return fail_with_name(part, "the key '", "' already has a value");
            } else if (child->origin != TomlOrigin::dotted) {
                return fail_with_name(part, "the table '", "' cannot get keys here");
            }
            parent = child;
        }
        if (find_child(*parent, key.last().name) != nullptr) {
            return fail_with_name(key.last(), "the key '", "' is defined twice");
        }
        return parent;
    }

    // ------------------------------------------------------------------
    // Headers

    std::expected<void, Error> parse_header() noexcept {
        const SourcePosition start = position();
        advance();
        const bool array = peek() == '[';
        if (array) {
            advance();
        }
        Key& key = key_;
        key.clear();
        if (const std::expected<void, Error> parsed = parse_key(key); !parsed) {
            return parsed;
        }
        if (peek() != ']' || (array && peek(1) != ']')) {
            return fail_here(array ? "expected ']]' after the key" : "expected ']' after the key");
        }
        advance(array ? 2 : 1);
        const std::expected<TomlValue*, Error> parent = header_parent(key);
        if (!parent) {
            return std::unexpected(parent.error());
        }
        const std::expected<TomlValue*, Error> table =
            array ? add_array_table(**parent, key.last(), start)
                  : define_table(**parent, key.last(), start);
        if (!table) {
            return std::unexpected(table.error());
        }
        current_ = *table;
        return {};
    }

    // The table that holds the last part of a header key. Each other part
    // names a table, or an array of tables, whose last table it goes into.
    std::expected<TomlValue*, Error> header_parent(const Key& key) noexcept {
        TomlValue* parent = document_->root_;
        for (const KeyPart& part : key.path()) {
            TomlValue* child = find_child(*parent, part.name);
            if (child == nullptr) {
                const std::expected<TomlValue*, Error> made =
                    add_table(*parent, part, TomlOrigin::implicit, part.position);
                if (!made) {
                    return made;
                }
                child = *made;
            } else if (child->type == TomlType::array &&
                       child->origin == TomlOrigin::array_of_tables) {
                child = child->last_child;
            } else if (child->type != TomlType::table || child->origin == TomlOrigin::value) {
                return fail_with_name(part, "'", "' is not a table that a header can extend");
            }
            parent = child;
        }
        return parent;
    }

    // The table of a [header]: a new one, or one that only other headers
    // named before.
    std::expected<TomlValue*, Error> define_table(TomlValue& parent, const KeyPart& last,
                                                  SourcePosition start) noexcept {
        TomlValue* existing = find_child(parent, last.name);
        if (existing == nullptr) {
            return add_table(parent, last, TomlOrigin::header, start);
        }
        if (existing->type != TomlType::table || existing->origin != TomlOrigin::implicit) {
            return fail_with_name(last, "the table '", "' is defined twice");
        }
        existing->origin = TomlOrigin::header;
        existing->position = start;
        return existing;
    }

    // A new table at the end of the array of a [[header]].
    std::expected<TomlValue*, Error> add_array_table(TomlValue& parent, const KeyPart& last,
                                                     SourcePosition start) noexcept {
        TomlValue* array = find_child(parent, last.name);
        if (array == nullptr) {
            const std::expected<TomlValue*, Error> made =
                new_value(TomlType::array, TomlOrigin::array_of_tables, start);
            if (!made) {
                return made;
            }
            array = *made;
            array->key = last.name;
            array->key_position = last.position;
            if (const std::expected<void, Error> added = add_to_table(parent, *array); !added) {
                return std::unexpected(added.error());
            }
        } else if (array->type != TomlType::array || array->origin != TomlOrigin::array_of_tables) {
            return fail_with_name(last, "'", "' is not an array of tables");
        }
        const std::expected<TomlValue*, Error> element =
            new_value(TomlType::table, TomlOrigin::header, start);
        if (element) {
            append_child(*array, **element);
        }
        return element;
    }

    // ------------------------------------------------------------------
    // Values

    // NOLINTNEXTLINE(misc-no-recursion): parse_value() limits the depth to max_depth.
    std::expected<TomlValue*, Error> parse_value(int depth) noexcept {
        const SourcePosition start = position();
        if (at_end()) {
            return fail_here("expected a value");
        }
        const char character = peek();
        if (character == '"' || character == '\'') {
            std::expected<std::string_view, Error> text;
            if (peek(1) == character && peek(2) == character) {
                text = character == '"' ? parse_multiline_basic_string()
                                        : parse_multiline_literal_string();
            } else {
                text = character == '"' ? parse_basic_string() : parse_literal_string();
            }
            if (!text) {
                return std::unexpected(text.error());
            }
            const std::expected<TomlValue*, Error> value =
                new_value(TomlType::string, TomlOrigin::value, start);
            if (value) {
                (*value)->string = *text;
            }
            return value;
        }
        if (character == '[' || character == '{') {
            if (depth == max_depth) {
                return fail_here("arrays and inline tables are nested too deep");
            }
            return character == '[' ? parse_array(depth + 1) : parse_inline_table(depth + 1);
        }
        return parse_bare_value();
    }

    // NOLINTNEXTLINE(misc-no-recursion): parse_value() limits the depth to max_depth.
    std::expected<TomlValue*, Error> parse_array(int depth) noexcept {
        const SourcePosition start = position();
        advance();
        const std::expected<TomlValue*, Error> array =
            new_value(TomlType::array, TomlOrigin::value, start);
        if (!array) {
            return array;
        }
        while (true) {
            if (const std::expected<void, Error> skipped = skip_blank_lines(); !skipped) {
                return std::unexpected(skipped.error());
            }
            if (at_end()) {
                return fail_at(start, "the array has no closing ']'");
            }
            if (peek() == ']') {
                advance();
                return array;
            }
            const std::expected<TomlValue*, Error> item = parse_value(depth);
            if (!item) {
                return item;
            }
            append_child(**array, **item);
            if (const std::expected<void, Error> skipped = skip_blank_lines(); !skipped) {
                return std::unexpected(skipped.error());
            }
            if (peek() == ',') {
                advance();
            } else if (peek() == ']') {
                advance();
                return array;
            } else if (at_end()) {
                return fail_at(start, "the array has no closing ']'");
            } else {
                return fail_here("expected ',' or ']' in the array");
            }
        }
    }

    // NOLINTNEXTLINE(misc-no-recursion): parse_value() limits the depth to max_depth.
    std::expected<TomlValue*, Error> parse_inline_table(int depth) noexcept {
        const SourcePosition start = position();
        advance();
        const std::expected<TomlValue*, Error> table =
            new_value(TomlType::table, TomlOrigin::value, start);
        if (!table) {
            return table;
        }
        while (true) {
            if (const std::expected<void, Error> skipped = skip_blank_lines(); !skipped) {
                return std::unexpected(skipped.error());
            }
            if (at_end()) {
                return fail_at(start, "the inline table has no closing '}'");
            }
            if (peek() == '}') {
                advance();
                return table;
            }
            if (const std::expected<void, Error> pair = parse_key_value(**table, depth); !pair) {
                return std::unexpected(pair.error());
            }
            if (const std::expected<void, Error> skipped = skip_blank_lines(); !skipped) {
                return std::unexpected(skipped.error());
            }
            if (peek() == ',') {
                advance();
            } else if (peek() == '}') {
                advance();
                return table;
            } else if (at_end()) {
                return fail_at(start, "the inline table has no closing '}'");
            } else {
                return fail_here("expected ',' or '}' in the inline table");
            }
        }
    }

    // A boolean, a number, or a date (which gives an error).
    std::expected<TomlValue*, Error> parse_bare_value() noexcept {
        const SourcePosition start = position();
        const std::size_t first = offset_;
        while (!at_end() && !ends_bare_value(peek())) {
            advance();
        }
        const std::string_view token = text_.substr(first, offset_ - first);
        if (token.empty()) {
            return fail_here("expected a value");
        }
        if (token == "true" || token == "false") {
            const std::expected<TomlValue*, Error> value =
                new_value(TomlType::boolean, TomlOrigin::value, start);
            if (value) {
                (*value)->boolean = token == "true";
            }
            return value;
        }
        if (looks_like_date_or_time(token)) {
            return fail(start, MessageBuilder().append("dates and times are not supported"));
        }
        return parse_number(token, start);
    }

    static bool looks_like_date_or_time(std::string_view token) noexcept {
        constexpr std::size_t year_digits = 4;
        constexpr std::size_t hour_digits = 2;
        const auto digits = [&](std::size_t count) noexcept {
            return token.size() > count &&
                   std::ranges::all_of(token.substr(0, count), is_decimal_digit);
        };
        return (digits(year_digits) && token[year_digits] == '-') ||
               (digits(hour_digits) && token[hour_digits] == ':');
    }

    // Reads digits of `base` with single '_' between them, from `index`.
    // Gives the index after them, or npos when they break the rules.
    static std::size_t read_digits(std::string_view text, std::size_t index, int base) noexcept {
        if (index >= text.size() || digit_value(text[index], base) < 0) {
            return std::string_view::npos;
        }
        ++index;
        while (index < text.size()) {
            if (text[index] == '_') {
                if (index + 1 >= text.size() || digit_value(text[index + 1], base) < 0) {
                    return std::string_view::npos;
                }
                ++index;
            } else if (digit_value(text[index], base) < 0) {
                break;
            }
            ++index;
        }
        return index;
    }

    static constexpr int decimal_base = 10;

    // The base of a number with a prefix (0x, 0o, 0b), or 10.
    static int number_base(std::string_view body) noexcept {
        constexpr int hex_base = 16;
        constexpr int octal_base = 8;
        constexpr int binary_base = 2;
        if (body.size() < 2 || body[0] != '0') {
            return decimal_base;
        }
        switch (body[1]) {
        case 'x':
            return hex_base;
        case 'o':
            return octal_base;
        case 'b':
            return binary_base;
        default:
            return decimal_base;
        }
    }

    std::expected<TomlValue*, Error> parse_number(std::string_view token,
                                                  SourcePosition start) noexcept {
        const bool negative = token[0] == '-';
        const bool has_sign = negative || token[0] == '+';
        const std::string_view body = has_sign ? token.substr(1) : token;
        if (body == "inf" || body == "nan") {
            const std::expected<TomlValue*, Error> value =
                new_value(TomlType::floating, TomlOrigin::value, start);
            if (value) {
                const double magnitude = body == "inf" ? std::numeric_limits<double>::infinity()
                                                       : std::numeric_limits<double>::quiet_NaN();
                (*value)->floating = negative ? -magnitude : magnitude;
            }
            return value;
        }
        const int base = number_base(body);
        if (base == decimal_base) {
            return parse_decimal(body, negative, start);
        }
        if (has_sign) {
            return fail(start, MessageBuilder().append(
                                   "a hexadecimal, octal or binary number cannot have a sign"));
        }
        if (read_digits(body, 2, base) != body.size()) {
            return fail(start, MessageBuilder().append("the number is not valid"));
        }
        return make_integer(body.substr(2), base, false, start);
    }

    // A decimal integer or a float, with no sign.
    std::expected<TomlValue*, Error> parse_decimal(std::string_view body, bool negative,
                                                   SourcePosition start) noexcept {
        const std::size_t integer_end = read_digits(body, 0, decimal_base);
        if (integer_end == std::string_view::npos) {
            return fail(start, MessageBuilder().append("the value is not valid"));
        }
        if (body[0] == '0' && integer_end > 1) {
            return fail(start, MessageBuilder().append("a number cannot start with a zero"));
        }
        if (integer_end == body.size()) {
            return make_integer(body, decimal_base, negative, start);
        }
        std::size_t index = integer_end;
        if (body[index] == '.') {
            index = read_digits(body, index + 1, decimal_base);
            if (index == std::string_view::npos) {
                return fail(start, MessageBuilder().append("expected a digit after '.'"));
            }
        }
        if (index < body.size() && (body[index] == 'e' || body[index] == 'E')) {
            ++index;
            if (index < body.size() && (body[index] == '+' || body[index] == '-')) {
                ++index;
            }
            index = read_digits(body, index, decimal_base);
            if (index == std::string_view::npos) {
                return fail(start, MessageBuilder().append("expected a digit in the exponent"));
            }
        }
        if (index != body.size()) {
            return fail(start, MessageBuilder().append("the number is not valid"));
        }
        return make_float(body, negative, start);
    }

    std::expected<TomlValue*, Error> make_integer(std::string_view digits, int base, bool negative,
                                                  SourcePosition start) noexcept {
        // The magnitude can be one more than the largest int64_t when the
        // number is negative.
        constexpr std::uint64_t max_positive = std::numeric_limits<std::int64_t>::max();
        const std::uint64_t limit = negative ? max_positive + 1 : max_positive;
        const auto unsigned_base = static_cast<std::uint64_t>(base);
        std::uint64_t magnitude = 0;
        for (const char character : digits) {
            if (character == '_') {
                continue;
            }
            const auto digit = static_cast<std::uint64_t>(digit_value(character, base));
            if (magnitude > (limit - digit) / unsigned_base) {
                return fail(start, MessageBuilder().append("the integer is too large"));
            }
            magnitude = (magnitude * unsigned_base) + digit;
        }
        const std::expected<TomlValue*, Error> value =
            new_value(TomlType::integer, TomlOrigin::value, start);
        if (value) {
            // 0 - magnitude in unsigned math, then the cast, gives the
            // negative value also for the smallest int64_t.
            (*value)->integer = negative ? static_cast<std::int64_t>(0 - magnitude)
                                         : static_cast<std::int64_t>(magnitude);
        }
        return value;
    }

    std::expected<TomlValue*, Error> make_float(std::string_view text, bool negative,
                                                SourcePosition start) noexcept {
        // The digits with no '_', for the decimal conversion.
        const std::expected<char*, Error> clean = new_text(text.size());
        if (!clean) {
            return std::unexpected(clean.error());
        }
        std::size_t size = 0;
        for (const char character : text) {
            if (character != '_') {
                (*clean)[size++] = character;
            }
        }
        const double magnitude = decimal_to_double(std::string_view(*clean, size));
        if (std::isinf(magnitude)) {
            return fail(start, MessageBuilder().append("the number is too large for a float"));
        }
        const std::expected<TomlValue*, Error> value =
            new_value(TomlType::floating, TomlOrigin::value, start);
        if (value) {
            (*value)->floating = negative ? -magnitude : magnitude;
        }
        return value;
    }

    // ------------------------------------------------------------------
    // Strings

    std::expected<std::string_view, Error> copy_text(std::string_view text) noexcept {
        if (text.empty()) {
            return std::string_view();
        }
        const std::expected<char*, Error> memory = new_text(text.size());
        if (!memory) {
            return std::unexpected(memory.error());
        }
        std::memcpy(*memory, text.data(), text.size());
        return std::string_view(*memory, text.size());
    }

    // Text that a string writes to: memory from the document, with room for
    // a size that the caller found before.
    class TextWriter {
      public:
        explicit TextWriter(char* memory) noexcept : memory_(memory) {}
        void add(char character) noexcept { memory_[size_++] = character; }
        void add_code_point(char32_t code_point) noexcept {
            encode_utf8(code_point, [this](char character) noexcept { add(character); });
        }
        [[nodiscard]] std::string_view view() const noexcept { return {memory_, size_}; }

      private:
        char* memory_;
        std::size_t size_ = 0;
    };

    std::expected<TextWriter, Error> new_writer(std::size_t capacity) noexcept {
        if (capacity == 0) {
            return TextWriter(nullptr);
        }
        const std::expected<char*, Error> memory = new_text(capacity);
        if (!memory) {
            return std::unexpected(memory.error());
        }
        return TextWriter(*memory);
    }

    // The bytes from the cursor to the first `quote` that no backslash
    // escapes (when `escapes` is true), or to a new line or the end. The text
    // of a string is never longer.
    [[nodiscard]] std::size_t scan_single_line(char quote, bool escapes) const noexcept {
        std::size_t index = offset_;
        while (index < text_.size() && text_[index] != quote && text_[index] != '\n') {
            index += escapes && text_[index] == '\\' ? std::size_t{2} : std::size_t{1};
        }
        return std::min(index, text_.size()) - offset_;
    }

    // The same for a multi-line string: up to three quotes, plus the two
    // quotes that can come before them at the end.
    [[nodiscard]] std::size_t scan_multiline(char quote, bool escapes) const noexcept {
        std::size_t index = offset_;
        while (index < text_.size()) {
            if (escapes && text_[index] == '\\') {
                index += 2;
                continue;
            }
            if (text_[index] == quote && index + 2 < text_.size() && text_[index + 1] == quote &&
                text_[index + 2] == quote) {
                break;
            }
            ++index;
        }
        return std::min(index, text_.size()) - offset_ + 2;
    }

    std::expected<void, Error> read_escape(TextWriter& writer) noexcept {
        const SourcePosition start = position();
        advance();
        if (at_end()) {
            return fail(start, MessageBuilder().append("the escape sequence is not complete"));
        }
        const char kind = peek();
        advance();
        switch (kind) {
        case 'b':
            writer.add('\b');
            return {};
        case 't':
            writer.add('\t');
            return {};
        case 'n':
            writer.add('\n');
            return {};
        case 'f':
            writer.add('\f');
            return {};
        case 'r':
            writer.add('\r');
            return {};
        case 'e':
            writer.add('\x1B');
            return {};
        case '"':
            writer.add('"');
            return {};
        case '\\':
            writer.add('\\');
            return {};
        case 'x':
        case 'u':
        case 'U':
            break;
        default:
            return fail(start, MessageBuilder().append("unknown escape sequence"));
        }
        // \xHH, \uHHHH or \UHHHHHHHH.
        std::string_view digit_text = "8";
        if (kind == 'x') {
            digit_text = "2";
        } else if (kind == 'u') {
            digit_text = "4";
        }
        constexpr int hex_base = 16;
        constexpr unsigned hex_bits = 4;
        const auto count = static_cast<std::size_t>(digit_text[0] - '0');
        char32_t code_point = 0;
        for (std::size_t index = 0; index < count; ++index) {
            const int digit = at_end() ? -1 : digit_value(peek(), hex_base);
            if (digit < 0) {
                return fail(start, MessageBuilder()
                                       .append("the escape sequence needs ")
                                       .append(digit_text)
                                       .append(" hexadecimal digits"));
            }
            code_point = (code_point << hex_bits) | static_cast<char32_t>(digit);
            advance();
        }
        if (code_point > max_code_point ||
            (code_point >= first_surrogate && code_point <= last_surrogate)) {
            return fail(start, MessageBuilder().append(
                                   "the escape sequence is not a Unicode scalar value"));
        }
        writer.add_code_point(code_point);
        return {};
    }

    std::expected<std::string_view, Error> parse_basic_string() noexcept {
        const SourcePosition start = position();
        advance();
        std::expected<TextWriter, Error> writer = new_writer(scan_single_line('"', true));
        if (!writer) {
            return std::unexpected(writer.error());
        }
        while (true) {
            if (at_end()) {
                return fail(start, MessageBuilder().append("the string has no closing quote"));
            }
            const char character = peek();
            if (character == '"') {
                advance();
                return writer->view();
            }
            if (character == '\n' || character == '\r') {
                return fail(start, MessageBuilder().append("the string has no closing quote"));
            }
            if (character == '\\') {
                if (const std::expected<void, Error> escape = read_escape(*writer); !escape) {
                    return std::unexpected(escape.error());
                }
                continue;
            }
            if (is_control(character)) {
                return fail_here("a control character in a string must be an escape sequence");
            }
            writer->add(character);
            advance();
        }
    }

    std::expected<std::string_view, Error> parse_literal_string() noexcept {
        const SourcePosition start = position();
        advance();
        std::expected<TextWriter, Error> writer = new_writer(scan_single_line('\'', false));
        if (!writer) {
            return std::unexpected(writer.error());
        }
        while (true) {
            if (at_end()) {
                return fail(start, MessageBuilder().append("the string has no closing quote"));
            }
            const char character = peek();
            if (character == '\'') {
                advance();
                return writer->view();
            }
            if (character == '\n' || character == '\r') {
                return fail(start, MessageBuilder().append("the string has no closing quote"));
            }
            if (is_control(character)) {
                return fail_here("a literal string cannot have a control character");
            }
            writer->add(character);
            advance();
        }
    }

    // A new line right after the opening quotes is not part of the text.
    void skip_first_newline() noexcept {
        if (peek() == '\n') {
            advance();
        } else if (peek() == '\r' && peek(1) == '\n') {
            advance(2);
        }
    }

    // At three or more quotes: true when they end the string. Then the
    // quotes after the first three are part of the text (at most two).
    std::expected<bool, Error> read_closing_quotes(char quote, TextWriter& writer) noexcept {
        constexpr std::size_t closing = 3;
        constexpr std::size_t max_extra = 2;
        std::size_t count = 0;
        while (peek(count) == quote) {
            ++count;
        }
        if (count < closing) {
            return false;
        }
        if (count > closing + max_extra) {
            return fail_here("a multi-line string cannot end with more than five quotes");
        }
        for (std::size_t index = closing; index < count; ++index) {
            writer.add(quote);
        }
        advance(count);
        return true;
    }

    // A new line in a multi-line string: a line feed, with or without a
    // carriage return before it. The text gets a line feed.
    std::expected<void, Error> read_text_newline(TextWriter& writer) noexcept {
        if (const std::expected<void, Error> newline = read_newline(); !newline) {
            return newline;
        }
        writer.add('\n');
        return {};
    }

    // At a backslash: true when only spaces and tabs come before the end of
    // the line.
    [[nodiscard]] bool at_line_ending_backslash() const noexcept {
        std::size_t index = offset_ + 1;
        while (index < text_.size() && (text_[index] == ' ' || text_[index] == '\t')) {
            ++index;
        }
        return index < text_.size() &&
               (text_[index] == '\n' ||
                (text_[index] == '\r' && index + 1 < text_.size() && text_[index + 1] == '\n'));
    }

    // An escape sequence, or a backslash at the end of a line: that one
    // skips itself and all white space and new lines after it.
    std::expected<void, Error> read_multiline_backslash(TextWriter& writer) noexcept {
        if (!at_line_ending_backslash()) {
            return read_escape(writer);
        }
        advance();
        while (!at_end() && (peek() == ' ' || peek() == '\t' || peek() == '\n' ||
                             (peek() == '\r' && peek(1) == '\n'))) {
            advance();
        }
        return {};
    }

    std::expected<std::string_view, Error> parse_multiline_basic_string() noexcept {
        const SourcePosition start = position();
        advance(3);
        skip_first_newline();
        std::expected<TextWriter, Error> writer = new_writer(scan_multiline('"', true));
        if (!writer) {
            return std::unexpected(writer.error());
        }
        while (true) {
            if (at_end()) {
                return fail(start, MessageBuilder().append("the string has no closing quotes"));
            }
            const char character = peek();
            if (character == '"') {
                const std::expected<bool, Error> closed = read_closing_quotes('"', *writer);
                if (!closed) {
                    return std::unexpected(closed.error());
                }
                if (*closed) {
                    return writer->view();
                }
                writer->add(character);
                advance();
            } else if (character == '\\') {
                if (const std::expected<void, Error> escape = read_multiline_backslash(*writer);
                    !escape) {
                    return std::unexpected(escape.error());
                }
            } else if (character == '\n' || character == '\r') {
                if (const std::expected<void, Error> newline = read_text_newline(*writer);
                    !newline) {
                    return std::unexpected(newline.error());
                }
            } else if (is_control(character)) {
                return fail_here("a control character in a string must be an escape sequence");
            } else {
                writer->add(character);
                advance();
            }
        }
    }

    std::expected<std::string_view, Error> parse_multiline_literal_string() noexcept {
        const SourcePosition start = position();
        advance(3);
        skip_first_newline();
        std::expected<TextWriter, Error> writer = new_writer(scan_multiline('\'', false));
        if (!writer) {
            return std::unexpected(writer.error());
        }
        while (true) {
            if (at_end()) {
                return fail(start, MessageBuilder().append("the string has no closing quotes"));
            }
            const char character = peek();
            if (character == '\'') {
                const std::expected<bool, Error> closed = read_closing_quotes('\'', *writer);
                if (!closed) {
                    return std::unexpected(closed.error());
                }
                if (*closed) {
                    return writer->view();
                }
                writer->add(character);
                advance();
            } else if (character == '\n' || character == '\r') {
                if (const std::expected<void, Error> newline = read_text_newline(*writer);
                    !newline) {
                    return std::unexpected(newline.error());
                }
            } else if (is_control(character)) {
                return fail_here("a literal string cannot have a control character");
            } else {
                writer->add(character);
                advance();
            }
        }
    }

    std::string_view text_;
    TomlDocument* document_;
    std::size_t offset_ = 0;
    std::uint32_t line_ = 1;
    std::uint32_t column_ = 1;
    TomlValue* current_ = nullptr;
    TomlFailure failure_;
    std::span<KeySlot> key_slots_;
    std::size_t key_count_ = 0;
    Key key_;
};

std::expected<TomlDocument, TomlFailure> TomlDocument::parse(std::string_view text,
                                                             const HostAllocator& allocator,
                                                             rkau_memory_tag tag) noexcept {
    TomlDocument document(allocator, tag);
    TomlParser parser(text, document);
    if (const std::expected<void, Error> parsed = parser.parse(); !parsed) {
        return std::unexpected(parser.failure(parsed.error()));
    }
    return document;
}

TomlDocument::TomlDocument(TomlDocument&& other) noexcept
    : allocator_(other.allocator_), tag_(other.tag_),
      chunks_(std::exchange(other.chunks_, nullptr)), used_(std::exchange(other.used_, 0)),
      root_(std::exchange(other.root_, nullptr)) {}

TomlDocument& TomlDocument::operator=(TomlDocument&& other) noexcept {
    if (this != &other) {
        release();
        allocator_ = other.allocator_;
        tag_ = other.tag_;
        chunks_ = std::exchange(other.chunks_, nullptr);
        used_ = std::exchange(other.used_, 0);
        root_ = std::exchange(other.root_, nullptr);
    }
    return *this;
}

TomlDocument::~TomlDocument() {
    release();
}

void TomlDocument::release() noexcept {
    while (chunks_ != nullptr) {
        TomlChunk* next = chunks_->next;
        allocator_.deallocate_array(reinterpret_cast<Unit*>(chunks_), chunks_->units, tag_);
        chunks_ = next;
    }
    used_ = 0;
    root_ = nullptr;
}

std::expected<void*, Error> TomlDocument::allocate(std::size_t size,
                                                   std::size_t alignment) noexcept {
    // Bytes in units after the header of the newest block.
    if (chunks_ != nullptr) {
        const std::size_t capacity = (chunks_->units - header_units) * unit_size;
        const std::size_t start = (used_ + alignment - 1) & ~(alignment - 1);
        if (start <= capacity && size <= capacity - start) {
            used_ = start + size;
            return reinterpret_cast<std::byte*>(reinterpret_cast<Unit*>(chunks_) + header_units) +
                   start;
        }
    }
    // A new block, large enough for this request.
    const std::size_t data_units = (std::max(size, chunk_bytes) + unit_size - 1) / unit_size;
    if (data_units > std::numeric_limits<std::size_t>::max() - header_units) {
        return std::unexpected(Error::out_of_memory);
    }
    const std::expected<Unit*, Error> units =
        allocator_.allocate_array<Unit>(header_units + data_units, tag_);
    if (!units) {
        return std::unexpected(units.error());
    }
    auto* chunk = ::new (static_cast<void*>(*units))
        TomlChunk{.next = chunks_, .units = header_units + data_units};
    chunks_ = chunk;
    used_ = size;
    return reinterpret_cast<std::byte*>(*units + header_units);
}

} // namespace rakit::audio::data
