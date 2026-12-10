// Tests of the event reader module: TOML values in, event definitions and
// diagnostics out.
#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "data/event_reader.hpp"
#include "data/toml.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"

#include <expected>
#include <string>
#include <string_view>

using rakit::audio::Array;
using rakit::audio::Diagnostic;
using rakit::audio::DiagnosticSink;
using rakit::audio::Error;
using rakit::audio::HostAllocator;
using rakit::audio::Severity;
using rakit::audio::data::EventDefinition;
using rakit::audio::data::read_event_file;
using rakit::audio::data::TomlDocument;
using rakit::test::CountingAllocator;

namespace {

constexpr rkau_memory_tag test_tag = 4;

// The result of a read: the events as "NAME@LINE:COLUMN SOUND@LINE:COLUMN"
// lines, the diagnostics as "warning|error LINE:COLUMN MESSAGE" lines, and
// "ok" or "invalid" at the end.
struct ReadResult {
    std::string events;
    std::string diagnostics;
    std::string status;
    // The play settings of the events as "NAME load=MODE loop=true|false"
    // lines.
    std::string settings;
};

std::string_view mode_name(rakit::audio::data::LoadMode mode) {
    switch (mode) {
    case rakit::audio::data::LoadMode::compressed:
        return "compressed";
    case rakit::audio::data::LoadMode::decoded:
        return "decoded";
    case rakit::audio::data::LoadMode::stream:
        return "stream";
    }
    return "?";
}

void record(void* user_data, const Diagnostic& diagnostic) noexcept {
    auto* text = static_cast<std::string*>(user_data);
    *text += diagnostic.severity == Severity::error ? "error " : "warning ";
    *text += std::to_string(diagnostic.position.line) + ":" +
             std::to_string(diagnostic.position.column) + " ";
    *text += diagnostic.message;
    *text += '\n';
}

std::string position_text(rakit::audio::SourcePosition position) {
    return std::to_string(position.line) + ":" + std::to_string(position.column);
}

ReadResult read(std::string_view text) {
    CountingAllocator allocator;
    const rkau_allocator callbacks = allocator.interface();
    const HostAllocator host(callbacks);
    const auto document = TomlDocument::parse(text, host, test_tag);
    if (!document) {
        return {.events = {}, .diagnostics = {}, .status = "toml error", .settings = {}};
    }
    ReadResult result;
    const DiagnosticSink sink(&record, &result.diagnostics);
    Array<EventDefinition> events(host, test_tag);
    const std::expected<void, Error> read_result = read_event_file(document->root(), sink, events);
    for (const EventDefinition& event : events.span()) {
        result.events += std::string(event.name) + "@" + position_text(event.position) + " " +
                         std::string(event.sound) + "@" + position_text(event.sound_position) +
                         "\n";
        result.settings += std::string(event.name) + " load=" + std::string(mode_name(event.load)) +
                           " loop=" + (event.loop ? "true" : "false") + "\n";
    }
    result.status = read_result ? "ok" : "invalid";
    return result;
}

} // namespace

TEST_CASE("event reader gives the events of a file in file order") {
    const ReadResult result = read("[events.footstep]\n"
                                   "sounds = ['step.wav']\n"
                                   "bus = 'master'\n"
                                   "\n"
                                   "[events.\"door open\"]\n"
                                   "sounds = [\"sfx/door.wav\"]\n");
    CHECK(result.status == "ok");
    CHECK(result.diagnostics.empty());
    CHECK(result.events == "footstep@1:9 step.wav@2:11\n"
                           "door open@5:9 sfx/door.wav@6:11\n");
}

TEST_CASE("event reader accepts a file with no events") {
    const ReadResult result = read("# nothing yet\n");
    CHECK(result.status == "ok");
    CHECK(result.events.empty());
    CHECK(result.diagnostics.empty());
}

TEST_CASE("event reader warns about unknown keys and keeps the event") {
    const ReadResult result = read("version = 1\n"
                                   "[events.a]\n"
                                   "sounds = ['a.wav']\n"
                                   "volum = 3\n");
    CHECK(result.status == "ok");
    CHECK(result.events == "a@2:9 a.wav@3:11\n");
    CHECK(result.diagnostics == "warning 1:1 unknown key 'version'\n"
                                "warning 4:1 unknown key 'volum'\n");
}

TEST_CASE("event reader warns about more than one sound and about a bus other than master") {
    const ReadResult result = read("[events.a]\n"
                                   "sounds = ['a.wav', 'b.wav']\n"
                                   "bus = 'music'\n");
    CHECK(result.status == "ok");
    CHECK(result.events == "a@1:9 a.wav@2:11\n");
    CHECK(result.diagnostics ==
          "warning 2:20 only the first sound plays; this version has no variants\n"
          "warning 3:7 unknown bus 'music'; the event plays on the master bus\n");
}

TEST_CASE("event reader gives an error for values of the wrong type and reports all of them") {
    const ReadResult result = read("events = 3\n");
    CHECK(result.status == "invalid");
    CHECK(result.diagnostics == "error 1:10 'events' must be a table\n");

    const ReadResult wrong = read("[events]\n"
                                  "a = 1\n"
                                  "[events.b]\n"
                                  "sounds = 'b.wav'\n"
                                  "bus = 2\n"
                                  "[events.d]\n"
                                  "sounds = [1]\n");
    CHECK(wrong.status == "invalid");
    CHECK(wrong.diagnostics == "error 2:5 the event 'a' must be a table\n"
                               "error 4:10 'sounds' must be a list of paths\n"
                               "error 5:7 'bus' must be a string\n"
                               "error 7:11 a sound path must be a string\n");
}

// Each of these has the right type, so the event loads and plays no sound,
// as with a missing sound file.
TEST_CASE("event reader warns about an event with no sound path and keeps the event") {
    const ReadResult result = read("[events.c]\n"
                                   "sounds = []\n"
                                   "[events.d]\n"
                                   "sounds = ['']\n"
                                   "[events.e]\n"
                                   "bus = 'master'\n"
                                   "[events.f]\n"
                                   "sounds = ['f.wav', '']\n");
    CHECK(result.status == "ok");
    CHECK(result.events == "c@1:9 @0:0\nd@3:9 @0:0\ne@5:9 @0:0\nf@7:9 f.wav@8:11\n");
    CHECK(result.diagnostics == "warning 2:10 'sounds' has no path; the event plays no sound\n"
                                "warning 4:11 the sound path is empty; the event plays no sound\n"
                                "warning 5:9 the event 'e' has no 'sounds'; it plays no sound\n"
                                "warning 8:20 the sound path is empty\n");
}

TEST_CASE("event reader shows control characters in a key as code points") {
    const ReadResult result = read("[events.a]\nsounds = ['a.wav']\n\"x\\u0001\\u001By\" = 1\n");
    CHECK(result.diagnostics == "warning 3:1 unknown key 'xU+0001U+001By'\n");
}

TEST_CASE("event reader cuts a long message at 256 bytes, before a code point") {
    // 300 times a 2-byte code point: the message must stay valid UTF-8.
    std::string key;
    for (int index = 0; index < 300; ++index) {
        key += "\xC3\xA9";
    }
    const ReadResult result = read("[events.a]\nsounds = ['a.wav']\n\"" + key + "\" = 1\n");
    const std::string prefix = "warning 3:1 ";
    REQUIRE(result.diagnostics.size() > prefix.size());
    const std::string message =
        result.diagnostics.substr(prefix.size(), result.diagnostics.size() - prefix.size() - 1);
    // "unknown key '" has 13 bytes, and 121 code points fill 242 more: the
    // 122nd does not fit in the last byte, but the closing quote does.
    CHECK(message.size() == 256);
    CHECK(message.starts_with("unknown key '\xC3\xA9"));
    CHECK(message.ends_with("\xC3\xA9'"));
}

TEST_CASE("event reader gives an error for an empty event name") {
    const ReadResult result = read("[events.'']\nsounds = ['a.wav']\n");
    CHECK(result.status == "invalid");
    CHECK(result.diagnostics == "error 1:9 an event name cannot be empty\n");
}

TEST_CASE("event reader gives out of memory when the list of events cannot grow") {
    CountingAllocator allocator;
    const rkau_allocator callbacks = allocator.interface();
    const HostAllocator host(callbacks);
    const auto document = TomlDocument::parse("[events.a]\nsounds = ['a.wav']\n", host, test_tag);
    REQUIRE(document);
    allocator.fail_after(0);
    std::string diagnostics;
    const DiagnosticSink sink(&record, &diagnostics);
    Array<EventDefinition> events(host, test_tag);
    const std::expected<void, Error> result = read_event_file(document->root(), sink, events);
    REQUIRE(!result);
    CHECK(result.error() == Error::out_of_memory);
}

TEST_CASE("event reader gives compressed and no loop when an event does not set them") {
    const ReadResult result = read("[events.a]\nsounds = ['a.ogg']\n");
    CHECK(result.status == "ok");
    CHECK(result.settings == "a load=compressed loop=false\n");
}

TEST_CASE("event reader reads the load mode and the loop of each event") {
    const ReadResult result = read("[events.a]\nsounds = ['a.ogg']\nload = 'decoded'\n"
                                   "[events.b]\nsounds = ['b.ogg']\nload = 'stream'\nloop = true\n"
                                   "[events.c]\nsounds = ['c.ogg']\nload = 'compressed'\n"
                                   "loop = false\n");
    CHECK(result.status == "ok");
    CHECK(result.diagnostics.empty());
    CHECK(result.settings == "a load=decoded loop=false\n"
                             "b load=stream loop=true\n"
                             "c load=compressed loop=false\n");
}

TEST_CASE("event reader gives an error for an unknown load mode or a load that is not text") {
    const ReadResult result = read("[events.a]\nsounds = ['a.ogg']\nload = 'Stream'\n"
                                   "[events.b]\nsounds = ['b.ogg']\nload = 1\n");
    CHECK(result.status == "invalid");
    CHECK(result.diagnostics ==
          "error 3:8 'load' must be \"compressed\", \"decoded\" or \"stream\"\n"
          "error 6:8 'load' must be \"compressed\", \"decoded\" or \"stream\"\n");
}

TEST_CASE("event reader gives an error for a loop that is not true or false") {
    const ReadResult result = read("[events.a]\nsounds = ['a.ogg']\nloop = 'yes'\n");
    CHECK(result.status == "invalid");
    CHECK(result.diagnostics == "error 3:8 'loop' must be true or false\n");
}
