// Tests of the event reader module: TOML values in, event definitions and
// diagnostics out.
#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/event_settings.hpp"
#include "core/host_allocator.hpp"
#include "data/event_reader.hpp"
#include "data/toml.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <string>
#include <string_view>

using rakit::audio::Diagnostic;
using rakit::audio::DiagnosticSink;
using rakit::audio::Error;
using rakit::audio::EventSettings;
using rakit::audio::HostAllocator;
using rakit::audio::LimitBehavior;
using rakit::audio::PickMode;
using rakit::audio::Severity;
using rakit::audio::data::EventDefinition;
using rakit::audio::data::EventFileDefinition;
using rakit::audio::data::read_event_file;
using rakit::audio::data::TomlDocument;
using rakit::test::CountingAllocator;

namespace {

constexpr rkau_memory_tag test_tag = 4;

// The result of a read: the events as "NAME@LINE:COLUMN" lines with each
// variant as " PATH@LINE:COLUMN", the settings of each event as one line, the
// diagnostics as "warning|error LINE:COLUMN MESSAGE" lines, and "ok" or
// "invalid" at the end.
struct ReadResult {
    std::string events;
    std::string settings;
    std::string diagnostics;
    std::string status;
    // The load modes of the events as "NAME load=MODE" lines.
    std::string loads;
    // The bus name of each event as "NAME@LINE:COLUMN".
    std::string buses;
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

std::string number_text(double value) {
    std::array<char, 32> text{};
    std::snprintf(text.data(), text.size(), "%g", value);
    return text.data();
}

const char* pick_text(PickMode pick) {
    switch (pick) {
    case PickMode::random:
        return "random";
    case PickMode::random_no_repeat:
        return "random_no_repeat";
    case PickMode::sequence:
        return "sequence";
    }
    return "?";
}

const char* limit_text(LimitBehavior behavior) {
    switch (behavior) {
    case LimitBehavior::skip:
        return "skip";
    case LimitBehavior::stop_oldest:
        return "stop_oldest";
    case LimitBehavior::stop_quietest:
        return "stop_quietest";
    }
    return "?";
}

// "pick=P volume=MIN..MAX pitch=MIN..MAX fade=IN/OUT loop=0|1 priority=N
// limit=N/BEHAVIOR".
std::string settings_text(const EventSettings& settings) {
    return std::string("pick=") + pick_text(settings.pick) +
           " volume=" + number_text(settings.volume_db.min) + ".." +
           number_text(settings.volume_db.max) +
           " pitch=" + number_text(settings.pitch_semitones.min) + ".." +
           number_text(settings.pitch_semitones.max) +
           " fade=" + number_text(settings.fade_in_seconds) + "/" +
           number_text(settings.fade_out_seconds) + " loop=" + (settings.loop ? "1" : "0") +
           " priority=" + std::to_string(settings.priority) +
           " limit=" + std::to_string(settings.max_instances) + "/" + limit_text(settings.at_limit);
}

ReadResult read(std::string_view text) {
    CountingAllocator allocator;
    const rkau_allocator callbacks = allocator.interface();
    const HostAllocator host(callbacks);
    const auto document = TomlDocument::parse(text, host, test_tag);
    if (!document) {
        return {
            .events = {},
            .settings = {},
            .diagnostics = {},
            .status = "toml error",
            .loads = {},
            .buses = {},
        };
    }
    ReadResult result;
    const DiagnosticSink sink(&record, &result.diagnostics);
    EventFileDefinition file(host, test_tag);
    const std::expected<void, Error> read_result = read_event_file(document->root(), sink, file);
    for (const EventDefinition& event : file.events.span()) {
        result.events += std::string(event.name) + "@" + position_text(event.position);
        for (std::uint32_t index = 0; index < event.variant_count; ++index) {
            const auto& variant = file.variants[event.first_variant + index];
            result.events +=
                " " + std::string(variant.path) + "@" + position_text(variant.position);
        }
        result.events += '\n';
        result.settings += settings_text(event.settings) + "\n";
        result.loads +=
            std::string(event.name) + " load=" + std::string(mode_name(event.load)) + "\n";
        result.buses += std::string(event.bus) + "@" + position_text(event.bus_position) + "\n";
    }
    result.status = read_result ? "ok" : "invalid";
    return result;
}

// The settings line of the only event in `text`, with a sound added at the
// end, or the status and the diagnostics when the read failed.
std::string settings_of(std::string_view text) {
    const ReadResult result = read(std::string(text) + "sounds = ['a.wav']\n");
    return result.status == "ok" ? result.settings : result.status + "\n" + result.diagnostics;
}

constexpr std::string_view default_settings =
    "pick=random volume=0..0 pitch=0..0 fade=0/0 loop=0 priority=128 limit=0/skip\n";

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

TEST_CASE("event reader gives each sound of an event as a variant, in file order") {
    const ReadResult result = read("[events.step]\n"
                                   "sounds = [\n"
                                   "  'step_1.wav',\n"
                                   "  'step_2.wav', 'step_3.wav',\n"
                                   "]\n"
                                   "[events.door]\n"
                                   "sounds = ['door.wav']\n");
    CHECK(result.status == "ok");
    CHECK(result.diagnostics.empty());
    CHECK(result.events == "step@1:9 step_1.wav@3:3 step_2.wav@4:3 step_3.wav@4:17\n"
                           "door@6:9 door.wav@7:11\n");
    CHECK(result.settings == std::string(default_settings) + std::string(default_settings));
}

TEST_CASE("event reader gives the bus name of each event with its place, and no warning") {
    const ReadResult result = read("[events.a]\n"
                                   "sounds = ['a.wav']\n"
                                   "bus = 'music'\n"
                                   "[events.b]\n"
                                   "sounds = ['b.wav']\n");
    CHECK(result.status == "ok");
    CHECK(result.events == "a@1:9 a.wav@2:11\nb@4:9 b.wav@5:11\n");
    CHECK(result.buses == "music@3:7\n@0:0\n");
    CHECK(result.diagnostics.empty());
}

TEST_CASE("event reader warns about an empty bus name, and the event plays on master") {
    const ReadResult result = read("[events.a]\nsounds = ['a.wav']\nbus = ''\n");
    CHECK(result.status == "ok");
    CHECK(result.diagnostics == "warning 3:7 the bus name is empty; the event plays on the master "
                                "bus\n");
    CHECK(result.buses == "@0:0\n");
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
    CHECK(result.events == "c@1:9\nd@3:9\ne@5:9\nf@7:9 f.wav@8:11\n");
    CHECK(result.diagnostics == "warning 2:10 'sounds' has no path; the event plays no sound\n"
                                "warning 4:11 the sound path is empty; the event plays no sound\n"
                                "warning 5:9 the event 'e' has no 'sounds'; it plays no sound\n"
                                "warning 8:20 the sound path is empty; the variant is left out\n");
}

TEST_CASE("event reader leaves out an empty first path when other paths follow") {
    const ReadResult result = read("[events.a]\nsounds = ['', 'b.wav']\n");
    CHECK(result.status == "ok");
    CHECK(result.events == "a@1:9 b.wav@2:15\n");
    CHECK(result.diagnostics == "warning 2:11 the sound path is empty; the variant is left out\n");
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
    EventFileDefinition file(host, test_tag);
    const std::expected<void, Error> result = read_event_file(document->root(), sink, file);
    REQUIRE(!result);
    CHECK(result.error() == Error::out_of_memory);
}

TEST_CASE("event reader gives the default settings to an event with only sounds") {
    CHECK(settings_of("[events.a]\n") == default_settings);
}

TEST_CASE("event reader reads the pick mode of an event") {
    CHECK(settings_of("[events.a]\npick = 'random'\n").starts_with("pick=random "));
    CHECK(settings_of("[events.a]\npick = 'random_no_repeat'\n")
              .starts_with("pick=random_no_repeat "));
    CHECK(settings_of("[events.a]\npick = 'sequence'\n").starts_with("pick=sequence "));
}

TEST_CASE("event reader reads a fixed or a random volume and pitch") {
    CHECK(settings_of("[events.a]\nvolume_db = -6\npitch_semitones = 2.5\n") ==
          "pick=random volume=-6..-6 pitch=2.5..2.5 fade=0/0 loop=0 priority=128 "
          "limit=0/skip\n");
    CHECK(settings_of("[events.a]\nvolume_db = [-12, -3.5]\npitch_semitones = [-2, 2]\n") ==
          "pick=random volume=-12..-3.5 pitch=-2..2 fade=0/0 loop=0 priority=128 "
          "limit=0/skip\n");
    // The limits are part of the range.
    CHECK(settings_of("[events.a]\nvolume_db = [-96, 24]\npitch_semitones = [-24, 24]\n") ==
          "pick=random volume=-96..24 pitch=-24..24 fade=0/0 loop=0 priority=128 "
          "limit=0/skip\n");
}

TEST_CASE("event reader reads fades, loop, priority and the instance limit") {
    CHECK(settings_of("[events.a]\n"
                      "fade_in = 0.25\n"
                      "fade_out = 2\n"
                      "loop = true\n"
                      "priority = 255\n"
                      "max_instances = 4\n"
                      "at_limit = 'stop_oldest'\n") ==
          "pick=random volume=0..0 pitch=0..0 fade=0.25/2 loop=1 priority=255 "
          "limit=4/stop_oldest\n");
    CHECK(settings_of("[events.a]\npriority = 0\nmax_instances = 65536\n"
                      "at_limit = 'stop_quietest'\n") ==
          "pick=random volume=0..0 pitch=0..0 fade=0/0 loop=0 priority=0 "
          "limit=65536/stop_quietest\n");
    CHECK(settings_of("[events.a]\nat_limit = 'skip'\nloop = false\n") == default_settings);
}

TEST_CASE("event reader gives an error with a place for a wrong pick or limit behavior") {
    CHECK(settings_of("[events.a]\npick = 'shuffle'\n") ==
          "invalid\nerror 2:8 'pick' must be 'random', 'random_no_repeat' or 'sequence'\n");
    CHECK(settings_of("[events.a]\npick = 1\n") ==
          "invalid\nerror 2:8 'pick' must be 'random', 'random_no_repeat' or 'sequence'\n");
    CHECK(settings_of("[events.a]\nat_limit = 'stop_newest'\n") ==
          "invalid\nerror 2:12 'at_limit' must be 'skip', 'stop_oldest' or 'stop_quietest'\n");
}

TEST_CASE("event reader gives an error with a place for a volume or pitch out of range") {
    CHECK(settings_of("[events.a]\nvolume_db = 24.5\n") ==
          "invalid\nerror 2:13 'volume_db' must be from -96 to 24\n");
    CHECK(settings_of("[events.a]\nvolume_db = [-97, 0]\n") ==
          "invalid\nerror 2:14 'volume_db' must be from -96 to 24\n");
    CHECK(settings_of("[events.a]\npitch_semitones = [0, 25]\n") ==
          "invalid\nerror 2:23 'pitch_semitones' must be from -24 to 24\n");
    CHECK(settings_of("[events.a]\npitch_semitones = -24.001\n") ==
          "invalid\nerror 2:19 'pitch_semitones' must be from -24 to 24\n");
    CHECK(settings_of("[events.a]\nvolume_db = nan\n") ==
          "invalid\nerror 2:13 'volume_db' must be from -96 to 24\n");
}

TEST_CASE("event reader gives an error with a place for a bad range form") {
    CHECK(settings_of("[events.a]\nvolume_db = [0, -6]\n") ==
          "invalid\nerror 2:13 the first value of 'volume_db' must not be more than the "
          "second\n");
    CHECK(settings_of("[events.a]\npitch_semitones = [1, 2, 3]\n") ==
          "invalid\nerror 2:19 'pitch_semitones' must be a number or a list of two numbers\n");
    CHECK(settings_of("[events.a]\npitch_semitones = [1]\n") ==
          "invalid\nerror 2:19 'pitch_semitones' must be a number or a list of two numbers\n");
    CHECK(settings_of("[events.a]\nvolume_db = '-3'\n") ==
          "invalid\nerror 2:13 'volume_db' must be a number or a list of two numbers\n");
    CHECK(settings_of("[events.a]\nvolume_db = [-3, 'x']\n") ==
          "invalid\nerror 2:18 'volume_db' must be a number or a list of two numbers\n");
}

TEST_CASE("event reader gives an error with a place for a bad fade, loop, priority or limit") {
    CHECK(settings_of("[events.a]\nfade_in = -0.5\n") ==
          "invalid\nerror 2:11 'fade_in' must be a number of seconds, 0 or more\n");
    CHECK(settings_of("[events.a]\nfade_out = inf\n") ==
          "invalid\nerror 2:12 'fade_out' must be a number of seconds, 0 or more\n");
    CHECK(settings_of("[events.a]\nfade_out = 'long'\n") ==
          "invalid\nerror 2:12 'fade_out' must be a number of seconds, 0 or more\n");
    CHECK(settings_of("[events.a]\nloop = 1\n") ==
          "invalid\nerror 2:8 'loop' must be true or false\n");
    CHECK(settings_of("[events.a]\npriority = 256\n") ==
          "invalid\nerror 2:12 'priority' must be a whole number from 0 to 255\n");
    CHECK(settings_of("[events.a]\npriority = 1.5\n") ==
          "invalid\nerror 2:12 'priority' must be a whole number from 0 to 255\n");
    CHECK(settings_of("[events.a]\nmax_instances = -1\n") ==
          "invalid\nerror 2:17 'max_instances' must be a whole number from 0 to 65536\n");
    CHECK(settings_of("[events.a]\nmax_instances = 65537\n") ==
          "invalid\nerror 2:17 'max_instances' must be a whole number from 0 to 65536\n");
}

TEST_CASE("event reader reports all bad settings of a file at once") {
    const ReadResult result = read("[events.a]\n"
                                   "pick = 'x'\n"
                                   "loop = 'yes'\n"
                                   "[events.b]\n"
                                   "priority = -1\n"
                                   "sounds = []\n");
    CHECK(result.status == "invalid");
    CHECK(result.diagnostics ==
          "error 2:8 'pick' must be 'random', 'random_no_repeat' or 'sequence'\n"
          "error 3:8 'loop' must be true or false\n"
          "warning 1:9 the event 'a' has no 'sounds'; it plays no sound\n"
          "error 5:12 'priority' must be a whole number from 0 to 255\n"
          "warning 6:10 'sounds' has no path; the event plays no sound\n");
}

TEST_CASE("event reader gives out of memory when the list of variants cannot grow") {
    CountingAllocator allocator;
    const rkau_allocator callbacks = allocator.interface();
    const HostAllocator host(callbacks);
    const auto document =
        TomlDocument::parse("[events.a]\nsounds = ['a.wav', 'b.wav']\n", host, test_tag);
    REQUIRE(document);
    std::string diagnostics;
    const DiagnosticSink sink(&record, &diagnostics);
    EventFileDefinition file(host, test_tag);
    // The first allocation is the list of events; the variants fail.
    REQUIRE(file.events.reserve(8));
    allocator.fail_after(0);
    const std::expected<void, Error> result = read_event_file(document->root(), sink, file);
    REQUIRE(!result);
    CHECK(result.error() == Error::out_of_memory);
}

TEST_CASE("event reader gives compressed when an event does not set its load mode") {
    const ReadResult result = read("[events.a]\nsounds = ['a.ogg']\n");
    CHECK(result.status == "ok");
    CHECK(result.loads == "a load=compressed\n");
}

TEST_CASE("event reader reads the load mode of each event") {
    const ReadResult result = read("[events.a]\nsounds = ['a.ogg']\nload = 'decoded'\n"
                                   "[events.b]\nsounds = ['b.ogg']\nload = 'stream'\n"
                                   "[events.c]\nsounds = ['c.ogg']\nload = 'compressed'\n");
    CHECK(result.status == "ok");
    CHECK(result.diagnostics.empty());
    CHECK(result.loads == "a load=decoded\n"
                          "b load=stream\n"
                          "c load=compressed\n");
}

TEST_CASE("event reader gives an error for an unknown load mode or a load that is not text") {
    const ReadResult result = read("[events.a]\nsounds = ['a.ogg']\nload = 'Stream'\n"
                                   "[events.b]\nsounds = ['b.ogg']\nload = 1\n");
    CHECK(result.status == "invalid");
    CHECK(result.diagnostics ==
          "error 3:8 'load' must be \"compressed\", \"decoded\" or \"stream\"\n"
          "error 6:8 'load' must be \"compressed\", \"decoded\" or \"stream\"\n");
}
