// Tests of the TOML parser module: text in, values and errors out.
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "data/toml.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

#ifndef _WIN32
#include <pthread.h>
#endif

using rakit::audio::Error;
using rakit::audio::HostAllocator;
using rakit::audio::data::TomlDocument;
using rakit::audio::data::TomlFailure;
using rakit::audio::data::TomlType;
using rakit::audio::data::TomlValue;
using rakit::test::CountingAllocator;

namespace {

constexpr rkau_memory_tag test_tag = 3;

std::expected<TomlDocument, TomlFailure> parse(CountingAllocator& allocator,
                                               std::string_view text) {
    const rkau_allocator callbacks = allocator.interface();
    return TomlDocument::parse(text, HostAllocator(callbacks), test_tag);
}

// The failure of a parse as "LINE:COLUMN MESSAGE", or "ok".
std::string failure_text(std::string_view text) {
    CountingAllocator allocator;
    const std::expected<TomlDocument, TomlFailure> document = parse(allocator, text);
    if (document) {
        return "ok";
    }
    return std::to_string(document.error().position.line) + ":" +
           std::to_string(document.error().position.column) + " " +
           std::string(document.error().message.view());
}

// A value for paths and indexes that do not exist, so that a check on it
// fails with no null pointer.
const TomlValue& missing_value() {
    static const TomlValue missing = [] {
        TomlValue value;
        value.key = "<missing>";
        return value;
    }();
    return missing;
}

// The value at a dotted path of plain keys, for example "a.b".
const TomlValue& at(const TomlValue& table, std::string_view path) {
    const TomlValue* value = &table;
    while (value != nullptr && !path.empty()) {
        const std::size_t dot = path.find('.');
        value = value->find(path.substr(0, dot));
        path = dot == std::string_view::npos ? std::string_view() : path.substr(dot + 1);
    }
    return value == nullptr ? missing_value() : *value;
}

std::size_t child_count(const TomlValue& value) {
    std::size_t count = 0;
    for (const TomlValue* child = value.first_child; child != nullptr; child = child->next) {
        ++count;
    }
    return count;
}

const TomlValue& child_at(const TomlValue& value, std::size_t index) {
    const TomlValue* child = value.first_child;
    for (; child != nullptr && index > 0; child = child->next) {
        --index;
    }
    return child == nullptr ? missing_value() : *child;
}

// The string value of `key` in a one-line document `key = VALUE`.
std::string string_of(std::string_view text) {
    CountingAllocator allocator;
    const std::expected<TomlDocument, TomlFailure> document = parse(allocator, text);
    if (!document) {
        return "<error " + std::string(document.error().message.view()) + ">";
    }
    const TomlValue* value = document->root().find("key");
    if (value == nullptr || value->type != TomlType::string) {
        return "<no string>";
    }
    return std::string(value->string);
}

} // namespace

TEST_CASE("toml parses strings, integers, floats and booleans with their positions") {
    CountingAllocator allocator;
    const std::expected<TomlDocument, TomlFailure> document =
        parse(allocator, "name = \"step\"\ncount = 42\n  gain = -1.5\nloop = true\n");
    REQUIRE(document);
    const TomlValue& root = document->root();
    CHECK(root.type == TomlType::table);
    CHECK(child_count(root) == 4);
    const TomlValue& name = at(root, "name");
    CHECK(name.type == TomlType::string);
    CHECK(name.string == "step");
    CHECK(name.position.line == 1);
    CHECK(name.position.column == 8);
    CHECK(name.key_position.column == 1);
    CHECK(at(root, "count").type == TomlType::integer);
    CHECK(at(root, "count").integer == 42);
    const TomlValue& gain = at(root, "gain");
    CHECK(gain.type == TomlType::floating);
    CHECK(gain.floating == -1.5);
    CHECK(gain.key_position.line == 3);
    CHECK(gain.key_position.column == 3);
    CHECK(at(root, "loop").type == TomlType::boolean);
    CHECK(at(root, "loop").boolean);
    CHECK(root.find("missing") == nullptr);
}

TEST_CASE("toml keeps the keys of a table in file order") {
    CountingAllocator allocator;
    const auto document = parse(allocator, "b = 1\na = 2\nc = 3\n");
    REQUIRE(document);
    CHECK(child_at(document->root(), 0).key == "b");
    CHECK(child_at(document->root(), 1).key == "a");
    CHECK(child_at(document->root(), 2).key == "c");
}

TEST_CASE("toml parses tables, sub-tables and dotted keys") {
    CountingAllocator allocator;
    const auto document = parse(allocator, "[events.footstep]\n"
                                           "sounds.first = 'a.wav'\n"
                                           "\"quoted key\" = 1\n"
                                           "[events.door]\n"
                                           "x = 2\n"
                                           "[events.footstep.extra]\n"
                                           "y = 3\n");
    REQUIRE(document);
    const TomlValue& root = document->root();
    const TomlValue& footstep = at(root, "events.footstep");
    CHECK(footstep.type == TomlType::table);
    CHECK(footstep.position.line == 1);
    CHECK(at(root, "events.footstep.sounds.first").string == "a.wav");
    CHECK(at(footstep, "quoted key").integer == 1);
    CHECK(at(root, "events.door.x").integer == 2);
    CHECK(at(root, "events.footstep.extra.y").integer == 3);
    CHECK(child_count(at(root, "events")) == 2);
}

TEST_CASE("toml accepts white space around the dots of a key and in headers") {
    CountingAllocator allocator;
    const auto document = parse(allocator, "[ a . b ]\nc . d = 1\n");
    REQUIRE(document);
    CHECK(at(document->root(), "a.b.c.d").integer == 1);
}

TEST_CASE("toml parses arrays over lines, with comments and a trailing comma") {
    CountingAllocator allocator;
    const auto document = parse(allocator, "sounds = [\n"
                                           "  'a.wav', # first\n"
                                           "  \"b.wav\",\n"
                                           "  [1, 2.5],\n"
                                           "]\n"
                                           "empty = []\n");
    REQUIRE(document);
    const TomlValue& sounds = at(document->root(), "sounds");
    CHECK(sounds.type == TomlType::array);
    REQUIRE(child_count(sounds) == 3);
    CHECK(child_at(sounds, 0).string == "a.wav");
    CHECK(child_at(sounds, 0).position.line == 2);
    CHECK(child_at(sounds, 0).position.column == 3);
    CHECK(child_at(sounds, 1).string == "b.wav");
    const TomlValue& inner = child_at(sounds, 2);
    CHECK(inner.type == TomlType::array);
    CHECK(child_at(inner, 0).integer == 1);
    CHECK(child_at(inner, 1).floating == 2.5);
    CHECK(child_count(at(document->root(), "empty")) == 0);
}

TEST_CASE("toml parses inline tables, also over lines with a trailing comma") {
    CountingAllocator allocator;
    const auto document = parse(allocator, "a = { x = 1, y.z = 'deep' }\n"
                                           "b = {\n"
                                           "  file = 'b.wav', # a comment\n"
                                           "  gain = 2,\n"
                                           "}\n"
                                           "c = {}\n");
    REQUIRE(document);
    const TomlValue& root = document->root();
    CHECK(at(root, "a.x").integer == 1);
    CHECK(at(root, "a.y.z").string == "deep");
    CHECK(at(root, "b.file").string == "b.wav");
    CHECK(at(root, "b.gain").integer == 2);
    CHECK(at(root, "c").type == TomlType::table);
    CHECK(child_count(at(root, "c")) == 0);
}

TEST_CASE("toml parses arrays of tables, also nested ones") {
    CountingAllocator allocator;
    const auto document = parse(allocator, "[[event]]\n"
                                           "name = 'a'\n"
                                           "[[event.sound]]\n"
                                           "file = 'a1'\n"
                                           "[[event.sound]]\n"
                                           "file = 'a2'\n"
                                           "[[event]]\n"
                                           "name = 'b'\n"
                                           "[event.extra]\n"
                                           "x = 1\n");
    REQUIRE(document);
    const TomlValue* events = document->root().find("event");
    REQUIRE(events != nullptr);
    CHECK(events->type == TomlType::array);
    REQUIRE(child_count(*events) == 2);
    const TomlValue& first = child_at(*events, 0);
    CHECK(at(first, "name").string == "a");
    REQUIRE(child_count(at(first, "sound")) == 2);
    CHECK(at(child_at(at(first, "sound"), 1), "file").string == "a2");
    const TomlValue& second = child_at(*events, 1);
    CHECK(at(second, "name").string == "b");
    CHECK(at(second, "extra.x").integer == 1);
    CHECK(second.position.line == 7);
}

TEST_CASE("toml reads the escape sequences of basic strings") {
    CHECK(string_of(R"(key = "a\tb\nc\"d\\e")") == "a\tb\nc\"d\\e");
    CHECK(string_of(R"(key = "\b\f\r\e")") == "\b\f\r\x1B");
    CHECK(string_of(R"(key = "\x41\xE9")") == "A\xC3\xA9");
    CHECK(string_of(R"(key = "\u00E9\U0001F600")") == "\xC3\xA9\xF0\x9F\x98\x80");
    CHECK(string_of("key = \"caf\xC3\xA9\"") == "caf\xC3\xA9");
    CHECK(string_of("key = \"\"").empty());
}

TEST_CASE("toml reads literal strings with no escapes") {
    CHECK(string_of(R"(key = 'C:\sounds\step.wav')") == R"(C:\sounds\step.wav)");
    CHECK(string_of("key = ''").empty());
}

TEST_CASE("toml reads multi-line basic strings") {
    CHECK(string_of("key = \"\"\"\nline 1\nline 2\"\"\"") == "line 1\nline 2");
    CHECK(string_of("key = \"\"\"a\r\nb\"\"\"") == "a\nb");
    CHECK(string_of("key = \"\"\"one \\\n    two \\  \n\n  three\"\"\"") == "one two three");
    CHECK(string_of("key = \"\"\"say \"hi\"\"\"\"\"") == "say \"hi\"\"");
    CHECK(string_of("key = \"\"\"tab\\t\"\"\"") == "tab\t");
}

TEST_CASE("toml reads multi-line literal strings") {
    CHECK(string_of("key = '''\nC:\\a\n'b''''") == "C:\\a\n'b'");
    CHECK(string_of("key = '''x'''''") == "x''");
}

TEST_CASE("toml reads integers in all bases, with underscores") {
    CountingAllocator allocator;
    const auto document = parse(allocator, "a = 1_000\nb = -17\nc = +5\nd = 0xFF_ff\n"
                                           "e = 0o17\nf = 0b1010\ng = 0\n"
                                           "h = 9223372036854775807\ni = -9223372036854775808\n");
    REQUIRE(document);
    const TomlValue& root = document->root();
    CHECK(at(root, "a").integer == 1000);
    CHECK(at(root, "b").integer == -17);
    CHECK(at(root, "c").integer == 5);
    CHECK(at(root, "d").integer == 0xFFFF);
    CHECK(at(root, "e").integer == 15);
    CHECK(at(root, "f").integer == 10);
    CHECK(at(root, "g").integer == 0);
    CHECK(at(root, "h").integer == std::numeric_limits<std::int64_t>::max());
    CHECK(at(root, "i").integer == std::numeric_limits<std::int64_t>::min());
}

TEST_CASE("toml reads floats with exponents, underscores, inf and nan") {
    CountingAllocator allocator;
    const auto document = parse(allocator, "a = 0.1\nb = 1e3\nc = -2.5E-2\nd = 1_000.000_5\n"
                                           "e = inf\nf = -inf\ng = nan\nh = 6.02e+023\ni = -0.0\n");
    REQUIRE(document);
    const TomlValue& root = document->root();
    CHECK(at(root, "a").floating == 0.1);
    CHECK(at(root, "b").floating == 1000.0);
    CHECK(at(root, "c").floating == -0.025);
    CHECK(at(root, "d").floating == 1000.0005);
    CHECK(at(root, "e").floating == std::numeric_limits<double>::infinity());
    CHECK(at(root, "f").floating == -std::numeric_limits<double>::infinity());
    CHECK(std::isnan(at(root, "g").floating));
    CHECK(at(root, "h").floating == 6.02e23);
    CHECK(std::signbit(at(root, "i").floating));
    CHECK(at(root, "b").type == TomlType::floating);
}

TEST_CASE("toml reads subnormal floats and numbers with more than 800 digits exactly") {
    CountingAllocator allocator;
    // 1 + 2^-53 is exactly half way between 1 and the next double: with no
    // more digits it rounds to even (1), and a 1 after 800 zeros makes it
    // round up.
    const std::string half = "1.00000000000000011102230246251565404236316680908203125";
    const std::string zeros(800, '0');
    const auto document =
        parse(allocator, "a = 5e-324\nb = 2.2250738585072011e-308\nc = 1e-400\nd = " + half +
                             "\ne = " + half + zeros + "1\nf = 1" + zeros + "e-800\n");
    REQUIRE(document);
    const TomlValue& root = document->root();
    CHECK(at(root, "a").floating == std::numeric_limits<double>::denorm_min());
    CHECK(at(root, "b").floating == 2.2250738585072011e-308);
    CHECK(at(root, "c").floating == 0.0);
    CHECK(at(root, "d").floating == 1.0);
    CHECK(at(root, "e").floating == 1.0000000000000002);
    CHECK(at(root, "f").floating == 1.0);
}

TEST_CASE("toml accepts comments, blank lines and CRLF line ends everywhere") {
    CountingAllocator allocator;
    const auto document =
        parse(allocator, "# top\r\n\r\n[a] # header\r\nx = 1 # value\r\n  \t\r\n#end");
    REQUIRE(document);
    CHECK(at(document->root(), "a.x").integer == 1);
}

TEST_CASE("toml accepts tabs in strings and comments, and '-' and '_' in bare keys") {
    CHECK(string_of("key = \"a\tb\"") == "a\tb");
    CHECK(string_of("key = 'a\tb'") == "a\tb");
    CHECK(string_of("key = '''a\tb'''") == "a\tb");
    CHECK(string_of("# a\tcomment\nkey = \"\"\"a\tb\"\"\"") == "a\tb");
    CountingAllocator allocator;
    const auto document = parse(allocator, "foot-step_2 = 1\n");
    REQUIRE(document);
    CHECK(at(document->root(), "foot-step_2").integer == 1);
}

namespace {

// A file with `count` keys of the same length (so that each compare looks at
// the bytes) in the root table, then `count` / 2 headers [t.hN].
std::string many_keys(int count) {
    std::string text;
    for (int index = 0; index < count; ++index) {
        text += "key_" + std::to_string(1000000 + index) + " = 1\n";
    }
    for (int index = 0; index < count / 2; ++index) {
        text += "[t.h" + std::to_string(index) + "]\n";
    }
    return text;
}

// The best time of three parses of `text`, so that a short stall of the
// machine does not count.
double best_parse_seconds(const std::string& text) {
    double best = 1e9;
    for (int run = 0; run < 3; ++run) {
        CountingAllocator allocator;
        const auto start = std::chrono::steady_clock::now();
        const auto document = parse(allocator, text);
        const double seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        CHECK(document.has_value());
        best = std::min(best, seconds);
    }
    return best;
}

} // namespace

// The duplicate check must not scan the whole table at each key: a 500 KB
// file with one large table once took 12 seconds. Four times the keys must
// take about four times as long (a scan at each key gives sixteen times).
// The test compares two sizes on the same machine, not with a clock limit.
TEST_CASE("toml parses tables with many keys and many headers in linear time") {
    const double small = best_parse_seconds(many_keys(10000));
    const double large = best_parse_seconds(many_keys(40000));
    CHECK(large < (8.0 * small) + 0.01);
    CountingAllocator allocator;
    const auto document = parse(allocator, many_keys(40000));
    REQUIRE(document);
    CHECK(at(document->root(), "key_1039999").integer == 1);
    CHECK(child_count(at(document->root(), "t")) == 20000);
    std::string keys;
    for (int index = 0; index < 50000; ++index) {
        keys += "key_" + std::to_string(1000000 + index) + " = 1\n";
    }
    CHECK(failure_text(keys + "key_1000123 = 2\n") ==
          "50001:1 the key 'key_1000123' is defined twice");
}

TEST_CASE("toml accepts a UTF-8 byte order mark at the start") {
    CHECK(string_of("\xEF\xBB\xBFkey = 'x'") == "x");
    CHECK(failure_text("\xEF\xBB\xBF= 1") == "1:1 expected a key");
    CHECK(failure_text("a = 1\n\xEF\xBB\xBF") == "2:1 expected a key");
}

TEST_CASE("toml accepts an empty file") {
    CHECK(failure_text("") == "ok");
    CHECK(failure_text("\n\n# only a comment") == "ok");
}

TEST_CASE("toml gives the line and column of a syntax error") {
    CHECK(failure_text("a = 1\nb 2\n") == "2:3 expected '=' after the key");
    CHECK(failure_text("a = \n") == "1:5 expected a value");
    CHECK(failure_text("a = 1 b = 2\n") == "1:7 expected a new line here");
    CHECK(failure_text("= 1\n") == "1:1 expected a key");
    CHECK(failure_text("[a\n") == "1:3 expected ']' after the key");
    CHECK(failure_text("[[a]\n") == "1:4 expected ']]' after the key");
    CHECK(failure_text("a = [1 2]\n") == "1:8 expected ',' or ']' in the array");
    CHECK(failure_text("a = [1,\n") == "1:5 the array has no closing ']'");
    CHECK(failure_text("a = {x = 1 y = 2}\n") == "1:12 expected ',' or '}' in the inline table");
    CHECK(failure_text("a = {x = 1,\n") == "1:5 the inline table has no closing '}'");
    CHECK(failure_text("a = {,}\n") == "1:6 expected a key");
}

TEST_CASE("toml counts columns in code points") {
    CHECK(failure_text("\"\xC3\xA9t\xC3\xA9\" 1\n") == "1:7 expected '=' after the key");
}

TEST_CASE("toml rejects keys and tables that are defined twice") {
    CHECK(failure_text("a = 1\na = 2\n") == "2:1 the key 'a' is defined twice");
    CHECK(failure_text("a = 1\n'a' = 2\n") == "2:1 the key 'a' is defined twice");
    CHECK(failure_text("[a]\n[a]\n") == "2:2 the table 'a' is defined twice");
    CHECK(failure_text("[a.b]\n[a]\n[a.b]\n") == "3:4 the table 'b' is defined twice");
    CHECK(failure_text("a.b = 1\na.b.c = 2\n") == "2:3 the key 'b' already has a value");
    CHECK(failure_text("a = 1\n[a]\n") == "2:2 the table 'a' is defined twice");
    CHECK(failure_text("[a]\nb = 1\n[a.b]\n") == "3:4 the table 'b' is defined twice");
}

TEST_CASE("toml lets headers define implicit tables and sub-tables of dotted tables") {
    CHECK(failure_text("[a.b.c]\n[a]\nx = 1\n[a.b]\ny = 2\n") == "ok");
    CHECK(failure_text("[f]\napple.color = 'red'\n[f.apple.texture]\nsmooth = true\n") == "ok");
    CHECK(failure_text("[f]\napple.color = 'red'\n[f.apple]\n") ==
          "3:4 the table 'apple' is defined twice");
}

TEST_CASE("toml rejects keys that go into a table from another place") {
    CHECK(failure_text("[a.b]\nx = 1\n[a]\nb.y = 2\n") == "4:1 the table 'b' cannot get keys here");
    CHECK(failure_text("a = {x = 1}\n[a.b]\n") ==
          "2:2 'a' is not a table that a header can extend");
    CHECK(failure_text("a = {x = 1}\na.y = 2\n") == "2:1 the table 'a' cannot get keys here");
    CHECK(failure_text("a = [1]\n[[a]]\n") == "2:3 'a' is not an array of tables");
    CHECK(failure_text("a = [{x = 1}]\n[a.b]\n") ==
          "2:2 'a' is not a table that a header can extend");
    CHECK(failure_text("[[a]]\n[a]\n") == "2:2 the table 'a' is defined twice");
    CHECK(failure_text("[a]\n[[a]]\n") == "2:3 'a' is not an array of tables");
}

TEST_CASE("toml rejects strings with no end, bad escapes and control characters") {
    CHECK(failure_text("a = \"abc\n") == "1:5 the string has no closing quote");
    CHECK(failure_text("a = 'abc") == "1:5 the string has no closing quote");
    CHECK(failure_text("a = \"\"\"abc\"\"\n") == "1:5 the string has no closing quotes");
    CHECK(failure_text("a = '''abc") == "1:5 the string has no closing quotes");
    CHECK(failure_text(R"(a = "\q")") == "1:6 unknown escape sequence");
    CHECK(failure_text(R"(a = "\u12")") == "1:6 the escape sequence needs 4 hexadecimal digits");
    CHECK(failure_text(R"(a = "\xZ0")") == "1:6 the escape sequence needs 2 hexadecimal digits");
    CHECK(failure_text(R"(a = "\UFFFFFFFF")") ==
          "1:6 the escape sequence is not a Unicode scalar value");
    CHECK(failure_text(R"(a = "\uD800")") ==
          "1:6 the escape sequence is not a Unicode scalar value");
    CHECK(failure_text("a = \"x\x01\"") ==
          "1:7 a control character in a string must be an escape sequence");
    CHECK(failure_text("a = 'x\x7F'") == "1:7 a literal string cannot have a control character");
    CHECK(failure_text("a = '''x\x1B'''") ==
          "1:9 a literal string cannot have a control character");
    CHECK(failure_text("a = \"\"\"x\"\"\"\"\"\"") ==
          "1:9 a multi-line string cannot end with more than five quotes");
    CHECK(failure_text("\"\"\"a\"\"\" = 1") == "1:1 a key cannot be a multi-line string");
    CHECK(failure_text("'''a''' = 1") == "1:1 a key cannot be a multi-line string");
}

TEST_CASE("toml rejects bad numbers and gives an error for dates") {
    CHECK(failure_text("a = 012\n") == "1:5 a number cannot start with a zero");
    CHECK(failure_text("a = 1__0\n") == "1:5 the value is not valid");
    CHECK(failure_text("a = 1_\n") == "1:5 the value is not valid");
    CHECK(failure_text("a = _1\n") == "1:5 the value is not valid");
    CHECK(failure_text("a = -0x10\n") ==
          "1:5 a hexadecimal, octal or binary number cannot have a sign");
    CHECK(failure_text("a = 0x\n") == "1:5 the number is not valid");
    CHECK(failure_text("a = 0b102\n") == "1:5 the number is not valid");
    CHECK(failure_text("a = 1.\n") == "1:5 expected a digit after '.'");
    CHECK(failure_text("a = .5\n") == "1:5 the value is not valid");
    CHECK(failure_text("a = 1e\n") == "1:5 expected a digit in the exponent");
    CHECK(failure_text("a = 1.5x\n") == "1:5 the number is not valid");
    CHECK(failure_text("a = 9223372036854775808\n") == "1:5 the integer is too large");
    CHECK(failure_text("a = -9223372036854775809\n") == "1:5 the integer is too large");
    CHECK(failure_text("a = 0x1_0000_0000_0000_0000\n") == "1:5 the integer is too large");
    CHECK(failure_text("a = 1e400\n") == "1:5 the number is too large for a float");
    CHECK(failure_text("a = 1979-05-27\n") == "1:5 dates and times are not supported");
    CHECK(failure_text("a = 07:32:00\n") == "1:5 dates and times are not supported");
    CHECK(failure_text("a = True\n") == "1:5 the value is not valid");
}

TEST_CASE("toml rejects text that is not valid UTF-8 and bare carriage returns") {
    CHECK(failure_text("a = 1\nb = '\xFF'\n") == "2:6 the file is not valid UTF-8");
    CHECK(failure_text("a = 1\rb = 2\n") == "1:6 a carriage return must come before a line feed");
    CHECK(failure_text("# x\x01\n") == "1:4 a comment cannot have a control character");
    CHECK(failure_text("# x\r") == "1:4 a comment cannot have a control character");
}

TEST_CASE("toml limits the nesting depth and the parts of a key") {
    std::string deep = "a = ";
    deep.append(64, '[');
    deep.append(64, ']');
    CHECK(failure_text(deep) == "ok");
    std::string too_deep = "a = ";
    too_deep.append(65, '[');
    too_deep.append(65, ']');
    CHECK(failure_text(too_deep) == "1:69 arrays and inline tables are nested too deep");
    std::string long_key = "k";
    for (int part = 1; part < 64; ++part) {
        long_key += ".k";
    }
    CHECK(failure_text(long_key + " = 1") == "ok");
    CHECK(failure_text(long_key + ".k = 1") == "1:129 a key can have at most 64 parts");
}

#ifndef _WIN32
namespace {

struct DeepParse {
    std::string text;
    bool parsed = false;
};

void* parse_deep(void* argument) {
    auto* deep = static_cast<DeepParse*>(argument);
    CountingAllocator allocator;
    deep->parsed = parse(allocator, deep->text).has_value();
    return nullptr;
}

// Parses `text` on a thread with a stack of `stack_bytes`.
bool parses_on_small_stack(std::string text, std::size_t stack_bytes) {
    DeepParse deep{.text = std::move(text), .parsed = false};
    // NOLINTNEXTLINE(misc-include-cleaner): pthread.h gives the type through a system header.
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, stack_bytes);
    // NOLINTNEXTLINE(misc-include-cleaner): pthread.h gives the type through a system header.
    pthread_t thread{};
    if (pthread_create(&thread, &attributes, &parse_deep, &deep) != 0) {
        pthread_attr_destroy(&attributes);
        return false;
    }
    pthread_join(thread, nullptr);
    pthread_attr_destroy(&attributes);
    return deep.parsed;
}

} // namespace

// Loader threads of games often have small stacks. 64 levels of inline
// tables once needed about 5 KiB of stack each.
TEST_CASE("toml parses the deepest nesting on a thread with a small stack") {
    // Sanitizers make each stack frame much larger.
    constexpr std::size_t stack_bytes = RAKIT_TEST_SANITIZED ? 1024 * 1024 : 128 * 1024;
    std::string tables = "x = ";
    for (int level = 0; level < 64; ++level) {
        tables += "{k = ";
    }
    tables += '1';
    tables.append(64, '}');
    CHECK(parses_on_small_stack(tables, stack_bytes));
    std::string arrays = "x = ";
    arrays.append(64, '[');
    arrays.append(64, ']');
    CHECK(parses_on_small_stack(arrays, stack_bytes));
}
#endif

TEST_CASE("toml releases all memory with the document") {
    CountingAllocator allocator;
    {
        std::string text = "[t]\n";
        for (int index = 0; index < 500; ++index) {
            text += "key" + std::to_string(index) + " = 'a string value that takes room'\n";
        }
        const auto document = parse(allocator, text);
        REQUIRE(document);
        CHECK(allocator.live_allocations(test_tag) > 1);
    }
    CHECK(allocator.live_allocations() == 0);
    CHECK(allocator.errors() == 0);
}

TEST_CASE("toml gives out of memory at each failed allocation and leaks nothing") {
    const std::string text = "[a]\nb = 'x'\nc = [1, 2.5, {d = true}]\n";
    for (std::size_t allowed = 0;; ++allowed) {
        CountingAllocator allocator;
        allocator.fail_after(allowed);
        const auto document = parse(allocator, text);
        if (document) {
            CHECK(allowed > 0);
            break;
        }
        CHECK(document.error().error == Error::out_of_memory);
        CHECK(allocator.live_allocations() == 0);
    }
}
