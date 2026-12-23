// Tests of the event reader module: TOML values in, event definitions and
// diagnostics out.
#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/event_settings.hpp"
#include "core/host_allocator.hpp"
#include "core/music_settings.hpp"
#include "core/panner.hpp"
#include "core/parameters.hpp"
#include "data/event_reader.hpp"
#include "data/param_reader.hpp"
#include "data/sound_keys.hpp"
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

using rakit::audio::AttenuationKind;
using rakit::audio::CurvePoint;
using rakit::audio::CurveTarget;
using rakit::audio::Diagnostic;
using rakit::audio::DiagnosticSink;
using rakit::audio::Error;
using rakit::audio::EventSettings;
using rakit::audio::HostAllocator;
using rakit::audio::LimitBehavior;
using rakit::audio::LoopExit;
using rakit::audio::ParamKind;
using rakit::audio::PickMode;
using rakit::audio::Severity;
using rakit::audio::StartAt;
using rakit::audio::data::CurveDefinition;
using rakit::audio::data::EventDefinition;
using rakit::audio::data::EventFileDefinition;
using rakit::audio::data::ParamDefinition;
using rakit::audio::data::read_event_file;
using rakit::audio::data::SoundSetDefinition;
using rakit::audio::data::SpatialDefinition;
using rakit::audio::data::TomlDocument;
using rakit::audio::data::ValueDefinition;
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
    // The loop points of the events as "START-END " or "none ".
    std::string loops;
    // How the loops of the events end, as "MODE SECONDS ".
    std::string loop_exits;
    std::string start_ats;
    // The bus name of each event as "NAME@LINE:COLUMN".
    std::string buses;
    // The parameters of each event, one line each (params_text).
    std::string params;
    // The curves of each event, one line each (curves_text).
    std::string curves;
    // The sound sets of each event, one line each (sets_text).
    std::string sets;
    // The 3D settings of each 3D event, one line each (spatial_text).
    std::string spatial;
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

const char* start_at_text(StartAt start_at) {
    switch (start_at) {
    case StartAt::now:
        return "now";
    case StartAt::bar:
        return "bar";
    case StartAt::beat:
        return "beat";
    case StartAt::half_beat:
        return "half_beat";
    case StartAt::quarter_beat:
        return "quarter_beat";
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

// "EVENT PARAM@LINE:COLUMN number MIN..MAX default=D smoothing=S" or
// "EVENT PARAM@LINE:COLUMN named VALUE@LINE:COLUMN... default=INDEX".
std::string params_text(const EventFileDefinition& file, const EventDefinition& event) {
    std::string text;
    for (std::uint32_t index = 0; index < event.param_count; ++index) {
        const ParamDefinition& param = file.params[event.first_param + index];
        text += std::string(event.name) + " " + std::string(param.name) + "@" +
                position_text(param.position);
        if (param.kind == ParamKind::number) {
            text += " number " + number_text(param.min) + ".." + number_text(param.max) +
                    " default=" + number_text(param.default_value) +
                    " smoothing=" + number_text(param.smoothing_seconds);
        } else {
            text += " named";
            for (std::uint32_t value = 0; value < param.value_count; ++value) {
                const ValueDefinition& named = file.values[param.first_value + value];
                text += " " + std::string(named.name) + "@" + position_text(named.position);
            }
            text += " default=" + number_text(param.default_value);
        }
        text += '\n';
    }
    return text;
}

const char* target_text(CurveTarget target) {
    switch (target) {
    case CurveTarget::volume_db:
        return "volume_db";
    case CurveTarget::pitch_semitones:
        return "pitch_semitones";
    case CurveTarget::low_pass_hz:
        return "low_pass_hz";
    case CurveTarget::high_pass_hz:
        return "high_pass_hz";
    }
    return "?";
}

// "EVENT PARAM TARGET@LINE:COLUMN X,Y X,Y...".
std::string curves_text(const EventFileDefinition& file, const EventDefinition& event) {
    std::string text;
    for (std::uint32_t index = 0; index < event.curve_count; ++index) {
        const CurveDefinition& curve = file.curves[event.first_curve + index];
        text += std::string(event.name) + " " +
                std::string(file.params[event.first_param + curve.param].name) + " " +
                target_text(curve.target) + "@" + position_text(curve.position);
        for (std::uint32_t point = 0; point < curve.point_count; ++point) {
            const CurvePoint& value = file.points[curve.first_point + point];
            text += " " + number_text(value.x) + "," + number_text(value.y);
        }
        text += '\n';
    }
    return text;
}

// "EVENT PARAM VALUE: PATH@LINE:COLUMN..." for each sound set.
std::string sets_text(const EventFileDefinition& file, const EventDefinition& event) {
    std::string text;
    for (std::uint32_t index = 0; index < event.set_count; ++index) {
        const SoundSetDefinition& set = file.sets[event.first_set + index];
        const ParamDefinition& param = file.params[event.first_param + event.set_param];
        text += std::string(event.name) + " " + std::string(param.name) + " " +
                std::string(file.values[param.first_value + set.value].name) + ":";
        for (std::uint32_t variant = 0; variant < set.variant_count; ++variant) {
            const auto& path = file.variants[set.first_variant + variant];
            text += " " + std::string(path.path) + "@" + position_text(path.position);
        }
        text += '\n';
    }
    return text;
}

const char* attenuation_text(AttenuationKind kind) {
    switch (kind) {
    case AttenuationKind::inverse:
        return "inverse";
    case AttenuationKind::linear:
        return "linear";
    case AttenuationKind::points:
        return "points";
    }
    return "?";
}

// "EVENT ATTENUATION MIN..MAX [X,Y...] doppler=D cone=INNER/OUTER/DB" for a
// 3D event, nothing for a 2D event.
std::string spatial_text(const EventFileDefinition& file, const EventDefinition& event) {
    const SpatialDefinition& spatial = event.spatial;
    if (!spatial.enabled) {
        return {};
    }
    std::string text = std::string(event.name) + " " + attenuation_text(spatial.attenuation) + " " +
                       number_text(spatial.min_distance) + ".." + number_text(spatial.max_distance);
    for (std::uint32_t point = 0; point < spatial.point_count; ++point) {
        const CurvePoint& value = file.points[spatial.first_point + point];
        text += " " + number_text(value.x) + "," + number_text(value.y);
    }
    return text + " doppler=" + number_text(spatial.doppler) +
           " cone=" + number_text(spatial.cone.inner_degrees) + "/" +
           number_text(spatial.cone.outer_degrees) + "/" +
           number_text(spatial.cone.outer_volume_db) + "\n";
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
            .loops = {},
            .loop_exits = {},
            .start_ats = {},
            .buses = {},
            .params = {},
            .curves = {},
            .sets = {},
            .spatial = {},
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
        if (const auto& points = event.settings.loop_points; points.has_value()) {
            result.loops += std::to_string(points->start) + "-" + std::to_string(points->end) + " ";
        } else {
            result.loops += "none ";
        }
        result.loop_exits += event.settings.loop_exit == LoopExit::now ? "now " : "pass_end ";
        result.loop_exits += number_text(event.settings.loop_exit_fade_seconds) + " ";
        result.start_ats += start_at_text(event.settings.start_at);
        result.buses += std::string(event.bus) + "@" + position_text(event.bus_position) + "\n";
        result.params += params_text(file, event);
        result.curves += curves_text(file, event);
        result.sets += sets_text(file, event);
        result.spatial += spatial_text(file, event);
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

// The loop points of an event with the keys `keys` from line 2 as "START-END "
// or "none ", and then the diagnostics; only the diagnostics after an error.
std::string loop_points_of(std::string_view keys) {
    const ReadResult result = read("[events.a]\n" + std::string(keys) + "\nsounds = ['a.wav']\n");
    return result.status == "ok" ? result.loops + result.diagnostics : result.diagnostics;
}

// How the loop of an event with the keys `keys` ends, and then the messages.
std::string loop_exit_of(std::string_view keys) {
    const ReadResult result = read("[events.a]\n" + std::string(keys) + "\nsounds = ['a.wav']\n");
    return result.status == "ok" ? result.loop_exits + result.diagnostics : result.diagnostics;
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

TEST_CASE("event reader reads where in the music an event starts") {
    for (const std::string text : {"now", "bar", "beat", "half_beat", "quarter_beat"}) {
        const ReadResult result =
            read("[events.a]\nstart_at = '" + text + "'\nsounds = ['a.wav']\n");
        CHECK(result.status == "ok");
        CHECK(result.start_ats == text);
        CHECK(result.diagnostics.empty());
    }
    CHECK(read("[events.a]\n").start_ats == "now");
    for (const std::string value : {"'end'", "1", "''"}) {
        const ReadResult result =
            read("[events.a]\nstart_at = " + value + "\nsounds = ['a.wav']\n");
        CHECK(result.diagnostics == "error 2:12 'start_at' must be 'now', 'bar', 'beat', "
                                    "'half_beat' or 'quarter_beat'\n");
    }
}

TEST_CASE("event reader reads the loop points of an event") {
    CHECK(loop_points_of("loop = true\nloop_start = 100\nloop_end = 4294967295") ==
          "100-4294967295 ");
    CHECK(loop_points_of("loop = true\nloop_start = 100") == "100-0 ");
    CHECK(loop_points_of("loop = true\nloop_end = 1") == "0-1 ");
    CHECK(loop_points_of("loop = true\nloop_start = 0") == "0-0 ");
    CHECK(loop_points_of("loop = true") == "none ");
}

TEST_CASE("event reader checks the loop points of an event") {
    CHECK(loop_points_of("loop = true\nloop_start = 100\nloop_end = 100") ==
          "error 4:12 'loop_end' must be after 'loop_start'\n");
    CHECK(loop_points_of("loop_end = 5\nloop_start = 100\nloop = true") ==
          "error 2:12 'loop_end' must be after 'loop_start'\n");
    CHECK(loop_points_of("loop = true\nloop_end = 0") ==
          "error 3:12 'loop_end' must be after the first frame\n");
    CHECK(loop_points_of("loop = true\nloop_start = -1").starts_with("error 3:14 "));
    CHECK(loop_points_of("loop = true\nloop_start = 0.5").starts_with("error 3:14 "));
    CHECK(loop_points_of("loop = true\nloop_end = 4294967296").starts_with("error 3:12 "));
    CHECK(loop_points_of("loop_start = 100\nloop_end = 200") ==
          "100-200 warning 2:1 'loop_start' does nothing with no 'loop = true'\n");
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

TEST_CASE("event reader reads a number parameter with its range, default and smoothing") {
    const ReadResult result = read("[events.engine]\n"
                                   "sounds = ['engine.wav']\n"
                                   "[events.engine.params.speed]\n"
                                   "range = [0, 1.5]\n"
                                   "default = 0.25\n"
                                   "smoothing = 0.2\n");
    CHECK(result.status == "ok");
    CHECK(result.diagnostics.empty());
    CHECK(result.params == "engine speed@3:23 number 0..1.5 default=0.25 smoothing=0.2\n");
}

TEST_CASE("event reader reads a named parameter with its names and default") {
    const ReadResult result = read("[events.step]\n"
                                   "sounds = ['step.wav']\n"
                                   "params.surface = { values = ['stone', 'grass', 'snow'], "
                                   "default = 'grass' }\n");
    CHECK(result.status == "ok");
    CHECK(result.diagnostics.empty());
    CHECK(result.params == "step surface@3:8 named stone@3:30 grass@3:39 snow@3:48 default=1\n");
}

TEST_CASE("event reader gives the start of the range or the first name when there is no "
          "default") {
    const ReadResult result = read("[events.a]\n"
                                   "sounds = ['a.wav']\n"
                                   "params.speed = { range = [2, 5] }\n"
                                   "params.surface = { values = ['stone', 'grass'] }\n");
    CHECK(result.status == "ok");
    CHECK(result.diagnostics.empty());
    CHECK(result.params == "a speed@3:8 number 2..5 default=2 smoothing=0\n"
                           "a surface@4:8 named stone@4:30 grass@4:39 default=0\n");
}

TEST_CASE("event reader gives the parameters of each event to that event") {
    const ReadResult result = read("[events.a]\n"
                                   "sounds = ['a.wav']\n"
                                   "params.x = { range = [0, 1] }\n"
                                   "[events.b]\n"
                                   "sounds = ['b.wav']\n"
                                   "[events.c]\n"
                                   "sounds = ['c.wav']\n"
                                   "params.y = { values = ['p'] }\n"
                                   "params.z = { range = [-1, 1], default = 0 }\n");
    CHECK(result.status == "ok");
    CHECK(result.params == "a x@3:8 number 0..1 default=0 smoothing=0\n"
                           "c y@8:8 named p@8:24 default=0\n"
                           "c z@9:8 number -1..1 default=0 smoothing=0\n");
}

TEST_CASE("event reader gives an error with a place for a bad number parameter") {
    const auto errors = [](std::string_view param) {
        const ReadResult result =
            read("[events.a]\nsounds = ['a.wav']\nparams.p = " + std::string(param) + "\n");
        return result.status + "\n" + result.diagnostics;
    };
    CHECK(errors("{ default = 1 }") ==
          "invalid\nerror 3:8 the parameter 'p' needs 'range' or 'values'\n");
    CHECK(errors("{ range = [0, 1], values = ['x'] }") ==
          "invalid\nerror 3:8 the parameter 'p' must have 'range' or 'values', not both\n");
    CHECK(errors("{ range = 1 }") == "invalid\nerror 3:22 'range' must be a list of two numbers\n");
    CHECK(errors("{ range = [0, 'x'] }") ==
          "invalid\nerror 3:22 'range' must be a list of two numbers\n");
    CHECK(errors("{ range = [0, 1, 2] }") ==
          "invalid\nerror 3:22 'range' must be a list of two numbers\n");
    CHECK(errors("{ range = [1, 1] }") ==
          "invalid\nerror 3:22 the first value of 'range' must be less than the second\n");
    CHECK(errors("{ range = [0, inf] }") ==
          "invalid\nerror 3:22 'range' must be a list of two numbers\n");
    CHECK(errors("{ range = [nan, 1] }") ==
          "invalid\nerror 3:22 'range' must be a list of two numbers\n");
    CHECK(errors("{ range = [0, 1], default = 2 }") ==
          "invalid\nerror 3:40 'default' must be a number in the range\n");
    CHECK(errors("{ range = [0, 1], default = 'x' }") ==
          "invalid\nerror 3:40 'default' must be a number in the range\n");
    CHECK(errors("{ range = [-0.5, 1], smoothing = -1 }") ==
          "invalid\nerror 3:45 'smoothing' must be a number of seconds, 0 or more\n");
    CHECK(errors("3") == "invalid\nerror 3:12 the parameter 'p' must be a table\n");
}

TEST_CASE("event reader gives an error with a place for a bad named parameter") {
    const auto errors = [](std::string_view param) {
        const ReadResult result =
            read("[events.a]\nsounds = ['a.wav']\nparams.p = " + std::string(param) + "\n");
        return result.status + "\n" + result.diagnostics;
    };
    CHECK(errors("{ values = [] }") ==
          "invalid\nerror 3:23 'values' must be a list of one or more names\n");
    CHECK(errors("{ values = 'x' }") ==
          "invalid\nerror 3:23 'values' must be a list of one or more names\n");
    CHECK(errors("{ values = ['x', 1] }") == "invalid\nerror 3:29 a value name must be text\n");
    CHECK(errors("{ values = ['x', ''] }") == "invalid\nerror 3:29 a value name cannot be empty\n");
    CHECK(errors("{ values = ['x', 'y', 'x'] }") ==
          "invalid\nerror 3:34 the value 'x' is in the list two times\n");
    CHECK(errors("{ values = ['x'], default = 'y' }") ==
          "invalid\nerror 3:40 'default' must be one of the values\n");
    CHECK(errors("{ values = ['x'], default = 0 }") ==
          "invalid\nerror 3:40 'default' must be one of the values\n");
    CHECK(errors("{ values = ['x'], smoothing = 1 }") ==
          "invalid\nerror 3:30 'smoothing' is only for a number parameter\n");
}

TEST_CASE("event reader warns about an unknown key of a parameter") {
    const ReadResult result =
        read("[events.a]\nsounds = ['a.wav']\nparams.p = { range = [0, 1], rnage = 2 }\n");
    CHECK(result.status == "ok");
    CHECK(result.diagnostics == "warning 3:30 unknown key 'rnage'\n");
    CHECK(result.params == "a p@3:8 number 0..1 default=0 smoothing=0\n");
}

TEST_CASE("event reader gives an error for an empty parameter name or a params value that is "
          "not a table") {
    CHECK(read("[events.a]\nsounds = ['a.wav']\nparams.'' = { range = [0, 1] }\n").diagnostics ==
          "error 3:8 a parameter name cannot be empty\n");
    CHECK(read("[events.a]\nsounds = ['a.wav']\nparams = 1\n").diagnostics ==
          "error 3:10 'params' must be a table\n");
}

TEST_CASE("event reader gives an error for more than 8 parameters or 32 names") {
    std::string many = "[events.a]\nsounds = ['a.wav']\n";
    for (int index = 0; index < 9; ++index) {
        many += "params.p" + std::to_string(index) + " = { range = [0, 1] }\n";
    }
    const ReadResult result = read(many);
    CHECK(result.status == "invalid");
    CHECK(result.diagnostics == "error 11:8 an event can have at most 8 parameters\n");

    std::string names = "[events.a]\nsounds = ['a.wav']\nparams.p = { values = [";
    for (int index = 0; index < 33; ++index) {
        names += "'n" + std::to_string(index) + "', ";
    }
    names += "] }\n";
    const ReadResult named = read(names);
    CHECK(named.status == "invalid");
    CHECK(named.diagnostics == "error 3:23 a parameter can have at most 32 values\n");
}

TEST_CASE("event reader reads curves with their parameter, target and points") {
    const ReadResult result = read("[events.engine]\n"
                                   "sounds = ['engine.wav']\n"
                                   "[[events.engine.curves]]\n"
                                   "param = 'speed'\n"
                                   "target = 'volume_db'\n"
                                   "points = [[0, -6], [1, 0]]\n"
                                   "[[events.engine.curves]]\n"
                                   "param = 'speed'\n"
                                   "target = 'pitch_semitones'\n"
                                   "points = [[0.5, 12]]\n"
                                   "[[events.engine.curves]]\n"
                                   "param = 'load'\n"
                                   "target = 'low_pass_hz'\n"
                                   "points = [[0, 1000], [0.25, 4000], [1, 12000]]\n"
                                   "[[events.engine.curves]]\n"
                                   "param = 'speed'\n"
                                   "target = 'high_pass_hz'\n"
                                   "points = [[0, 10], [1, 20000]]\n"
                                   "[events.engine.params]\n"
                                   "speed = { range = [0, 1] }\n"
                                   "load = { range = [0, 1] }\n");
    CHECK(result.status == "ok");
    CHECK(result.diagnostics.empty());
    CHECK(result.curves == "engine speed volume_db@3:1 0,-6 1,0\n"
                           "engine speed pitch_semitones@7:1 0.5,12\n"
                           "engine load low_pass_hz@11:1 0,1000 0.25,4000 1,12000\n"
                           "engine speed high_pass_hz@15:1 0,10 1,20000\n");
}

TEST_CASE("event reader gives an error with a place for a bad curve") {
    const auto errors = [](std::string_view curve) {
        const ReadResult result = read("[events.a]\nsounds = ['a.wav']\n"
                                       "params.speed = { range = [0, 1] }\n"
                                       "params.surface = { values = ['stone'] }\n"
                                       "[[events.a.curves]]\n" +
                                       std::string(curve));
        return result.status + "\n" + result.diagnostics;
    };
    constexpr std::string_view volume = "target = 'volume_db'\npoints = [[0, 0]]\n";
    CHECK(errors(volume) == "invalid\nerror 5:1 a curve needs 'param'\n");
    CHECK(errors("param = 1\n" + std::string(volume)) ==
          "invalid\nerror 6:9 'param' must be the name of a parameter of the event\n");
    CHECK(errors("param = 'sped'\n" + std::string(volume)) ==
          "invalid\nerror 6:9 'param' must be the name of a parameter of the event\n");
    CHECK(errors("param = 'surface'\n" + std::string(volume)) ==
          "invalid\nerror 6:9 a curve needs a number parameter; 'surface' has names\n");
    CHECK(errors("param = 'speed'\npoints = [[0, 0]]\n") ==
          "invalid\nerror 5:1 a curve needs 'target'\n");
    CHECK(errors("param = 'speed'\ntarget = 'volume'\npoints = [[0, 0]]\n") ==
          "invalid\nerror 7:10 'target' must be 'volume_db', 'pitch_semitones', 'low_pass_hz' "
          "or 'high_pass_hz'\n");
    CHECK(errors("param = 'speed'\ntarget = 'volume_db'\n") ==
          "invalid\nerror 5:1 a curve needs 'points'\n");
    CHECK(errors("param = 'speed'\ntarget = 'volume_db'\npoints = []\n") ==
          "invalid\nerror 8:10 'points' must be a list of one or more [x, y] pairs\n");
    CHECK(errors("param = 'speed'\ntarget = 'volume_db'\npoints = [[0, 0, 1]]\n") ==
          "invalid\nerror 8:11 'points' must be a list of one or more [x, y] pairs\n");
    CHECK(errors("param = 'speed'\ntarget = 'volume_db'\npoints = [0, 1]\n") ==
          "invalid\nerror 8:11 'points' must be a list of one or more [x, y] pairs\n");
    CHECK(errors("param = 'speed'\ntarget = 'volume_db'\npoints = [[0, nan]]\n") ==
          "invalid\nerror 8:11 'points' must be a list of one or more [x, y] pairs\n");
    CHECK(errors("param = 'speed'\ntarget = 'volume_db'\npoints = [[0.5, 0], [0.5, 1]]\n") ==
          "invalid\nerror 8:21 the x values of 'points' must go up\n");
    CHECK(errors("param = 'speed'\ntarget = 'volume_db'\npoints = [[0, 0], [1.5, 1]]\n") ==
          "invalid\nerror 8:19 each x of 'points' must be in the range of 'speed'\n");
    CHECK(errors("param = 'speed'\ntarget = 'volume_db'\npoints = [[0, 25]]\n") ==
          "invalid\nerror 8:11 each y of 'points' must be from -96 to 24\n");
    CHECK(errors("param = 'speed'\ntarget = 'pitch_semitones'\npoints = [[0, -25]]\n") ==
          "invalid\nerror 8:11 each y of 'points' must be from -24 to 24\n");
    CHECK(errors("param = 'speed'\ntarget = 'low_pass_hz'\npoints = [[0, 9]]\n") ==
          "invalid\nerror 8:11 each y of 'points' must be from 10 to 20000\n");
    CHECK(errors("param = 'speed'\ntarget = 'high_pass_hz'\npoints = [[0, 20001]]\n") ==
          "invalid\nerror 8:11 each y of 'points' must be from 10 to 20000\n");
}

TEST_CASE("event reader warns about an unknown key of a curve") {
    const ReadResult result = read("[events.a]\nsounds = ['a.wav']\n"
                                   "params.speed = { range = [0, 1] }\n"
                                   "curves = [{ param = 'speed', target = 'volume_db', "
                                   "points = [[0, 0]], shape = 'linear' }]\n");
    CHECK(result.status == "ok");
    CHECK(result.diagnostics == "warning 4:71 unknown key 'shape'\n");
    CHECK(result.curves == "a speed volume_db@4:11 0,0\n");
}

TEST_CASE("event reader gives an error for curves that are not a list of tables, or more than "
          "16 curves or 64 points") {
    CHECK(read("[events.a]\nsounds = ['a.wav']\ncurves = 1\n").diagnostics ==
          "error 3:10 'curves' must be a list of tables\n");
    CHECK(read("[events.a]\nsounds = ['a.wav']\ncurves = [1]\n").diagnostics ==
          "error 3:11 'curves' must be a list of tables\n");
    std::string many = "[events.a]\nsounds = ['a.wav']\nparams.s = { range = [0, 1] }\n";
    for (int index = 0; index < 17; ++index) {
        many += "[[events.a.curves]]\nparam = 's'\ntarget = 'volume_db'\npoints = [[0, 0]]\n";
    }
    const ReadResult result = read(many);
    CHECK(result.status == "invalid");
    CHECK(result.diagnostics == "error 68:1 an event can have at most 16 curves\n");

    std::string points = "[events.a]\nsounds = ['a.wav']\nparams.s = { range = [0, 100] }\n"
                         "curves = [{ param = 's', target = 'volume_db', points = [";
    for (int index = 0; index < 65; ++index) {
        points += "[" + std::to_string(index) + ", 0], ";
    }
    points += "] }]\n";
    const ReadResult long_curve = read(points);
    CHECK(long_curve.status == "invalid");
    CHECK(long_curve.diagnostics == "error 4:57 a curve can have at most 64 points\n");
}

TEST_CASE("event reader reads the sound sets of a named parameter") {
    const ReadResult result = read("[events.step]\n"
                                   "sounds = ['step.wav']\n"
                                   "[events.step.sound_sets]\n"
                                   "param = 'surface'\n"
                                   "grass = ['grass_1.wav']\n"
                                   "stone = ['stone_1.wav', 'stone_2.wav']\n"
                                   "[events.step.params.surface]\n"
                                   "values = ['stone', 'grass', 'snow']\n");
    CHECK(result.status == "ok");
    CHECK(result.diagnostics.empty());
    CHECK(result.events == "step@1:9 step.wav@2:11\n");
    CHECK(result.sets == "step surface grass: grass_1.wav@5:10\n"
                         "step surface stone: stone_1.wav@6:10 stone_2.wav@6:25\n");
}

TEST_CASE("event reader warns about a value with no sound set when the event has no sounds") {
    const ReadResult result = read("[events.step]\n"
                                   "params.surface = { values = ['stone', 'grass', 'snow'] }\n"
                                   "sound_sets = { param = 'surface', stone = ['s.wav'] }\n");
    CHECK(result.status == "ok");
    CHECK(result.events == "step@1:9\n");
    CHECK(result.diagnostics ==
          "warning 3:1 the value 'grass' of 'surface' has no sound set and the event has no "
          "'sounds'; it plays no sound\n"
          "warning 3:1 the value 'snow' of 'surface' has no sound set and the event has no "
          "'sounds'; it plays no sound\n");
    CHECK(result.sets == "step surface stone: s.wav@3:44\n");
}

TEST_CASE("event reader warns about a sound set with no path") {
    const ReadResult result =
        read("[events.step]\n"
             "sounds = ['step.wav']\n"
             "params.surface = { values = ['stone', 'grass'] }\n"
             "sound_sets = { param = 'surface', stone = [], grass = [''] }\n");
    CHECK(result.status == "ok");
    CHECK(result.diagnostics == "warning 4:43 the sound set 'stone' has no path\n"
                                "warning 4:56 the sound path is empty; the variant is left out\n");
    CHECK(result.sets == "step surface stone:\nstep surface grass:\n");
}

TEST_CASE("event reader gives an error with a place for bad sound sets") {
    const auto errors = [](std::string_view sets) {
        const ReadResult result = read("[events.a]\nsounds = ['a.wav']\n"
                                       "params.speed = { range = [0, 1] }\n"
                                       "params.surface = { values = ['stone'] }\n"
                                       "sound_sets = " +
                                       std::string(sets) + "\n");
        return result.status + "\n" + result.diagnostics;
    };
    CHECK(errors("1") == "invalid\nerror 5:14 'sound_sets' must be a table\n");
    CHECK(errors("{ stone = ['s.wav'] }") == "invalid\nerror 5:14 'sound_sets' needs 'param'\n");
    CHECK(errors("{ param = 'surfase', stone = ['s.wav'] }") ==
          "invalid\nerror 5:24 'param' must be the name of a parameter of the event\n");
    CHECK(errors("{ param = 'speed' }") ==
          "invalid\nerror 5:24 sound sets need a named parameter; 'speed' is a number "
          "parameter\n");
    CHECK(errors("{ param = 'surface', snow = ['s.wav'] }") ==
          "invalid\nerror 5:35 'snow' is not a value of 'surface'\n");
    CHECK(errors("{ param = 'surface', stone = 's.wav' }") ==
          "invalid\nerror 5:43 'stone' must be a list of paths\n");
    CHECK(errors("{ param = 'surface', stone = [1] }") ==
          "invalid\nerror 5:44 a sound path must be a string\n");
}

TEST_CASE("event reader warns about a value whose sound set has no path when the event has no "
          "sounds") {
    const ReadResult result = read("[events.step]\n"
                                   "params.surface = { values = ['stone'] }\n"
                                   "sound_sets = { param = 'surface', stone = [''] }\n");
    CHECK(result.status == "ok");
    CHECK(result.diagnostics ==
          "warning 3:44 the sound path is empty; the variant is left out\n"
          "warning 3:1 the value 'stone' of 'surface' has no sound set and the event has no "
          "'sounds'; it plays no sound\n");
}

TEST_CASE("event reader gives an error for a range end that does not fit in a float") {
    const auto errors = [](std::string_view range) {
        const ReadResult result = read(
            "[events.a]\nsounds = ['a.wav']\nparams.p = { range = " + std::string(range) + " }\n");
        return result.status + "\n" + result.diagnostics;
    };
    CHECK(errors("[-1.7e308, 1.7e308]") ==
          "invalid\nerror 3:22 the values of 'range' must fit in a float (at most 3.4e38)\n");
    CHECK(errors("[0, 1e39]") ==
          "invalid\nerror 3:22 the values of 'range' must fit in a float (at most 3.4e38)\n");
    CHECK(errors("[-3.4e38, 3.4e38]") == "ok\n");
}

TEST_CASE("event reader reads the 3D settings of a spatial table") {
    const ReadResult result = read("[events.flat]\nsounds = ['a.wav']\n"
                                   "[events.near]\nsounds = ['a.wav']\n"
                                   "spatial = {}\n"
                                   "[events.bee]\nsounds = ['bee.wav']\n"
                                   "[events.bee.spatial]\n"
                                   "min_distance = 0.5\n"
                                   "max_distance = 40\n"
                                   "attenuation = 'linear'\n"
                                   "doppler = 2.5\n"
                                   "cone_inner_degrees = 60\n"
                                   "cone_outer_degrees = 180\n"
                                   "cone_outer_volume_db = -12\n"
                                   "[events.horn]\nsounds = ['horn.wav']\n"
                                   "spatial.attenuation = [[0, 0], [10, -6.5], [50, -96]]\n"
                                   "spatial.doppler = 0\n");
    CHECK(result.status == "ok");
    CHECK(result.diagnostics.empty());
    CHECK(result.spatial == "near inverse 1..100 doppler=1 cone=360/360/0\n"
                            "bee linear 0.5..40 doppler=2.5 cone=60/180/-12\n"
                            "horn points 1..100 0,0 10,-6.5 50,-96 doppler=0 cone=360/360/0\n");
}

TEST_CASE("event reader gives an error with a place for bad 3D settings") {
    const auto errors = [](std::string_view spatial) {
        const ReadResult result =
            read("[events.a]\nsounds = ['a.wav']\n[events.a.spatial]\n" + std::string(spatial));
        return result.status + "\n" + result.diagnostics;
    };
    CHECK(errors("min_distance = 0\n") ==
          "invalid\nerror 4:16 'min_distance' must be a distance more than 0\n");
    CHECK(errors("max_distance = 'far'\n") ==
          "invalid\nerror 4:16 'max_distance' must be a distance more than 0\n");
    CHECK(errors("max_distance = inf\n") ==
          "invalid\nerror 4:16 'max_distance' must be a distance more than 0\n");
    CHECK(errors("min_distance = 200\n") == "invalid\nerror 4:1 'max_distance' must be more than "
                                            "'min_distance' (the defaults are 1 and 100)\n");
    CHECK(errors("min_distance = 5\nmax_distance = 5\n") ==
          "invalid\nerror 5:1 'max_distance' must be more than 'min_distance' (the defaults are 1 "
          "and 100)\n");
    CHECK(errors("attenuation = 'log'\n") ==
          "invalid\nerror 4:15 'attenuation' must be 'inverse', 'linear' or a list of "
          "[distance, dB] points\n");
    CHECK(errors("attenuation = []\n") ==
          "invalid\nerror 4:15 'attenuation' must be 'inverse', 'linear' or a list of "
          "[distance, dB] points\n");
    CHECK(errors("attenuation = [[1, 0, 2]]\n") ==
          "invalid\nerror 4:16 'attenuation' must be 'inverse', 'linear' or a list of "
          "[distance, dB] points\n");
    CHECK(errors("attenuation = [[-1, 0]]\n") ==
          "invalid\nerror 4:16 each distance of 'attenuation' must be 0 or more\n");
    CHECK(errors("attenuation = [[1, 0], [1, -6]]\n") ==
          "invalid\nerror 4:24 the distances of 'attenuation' must go up\n");
    CHECK(errors("attenuation = [[1, 1]]\n") ==
          "invalid\nerror 4:16 each dB of 'attenuation' must be from -96 to 0\n");
    CHECK(errors("attenuation = [[1, nan]]\n") ==
          "invalid\nerror 4:16 each dB of 'attenuation' must be from -96 to 0\n");
    CHECK(errors("attenuation = [[1, 0]]\nmin_distance = 2\nmax_distance = 9\n") ==
          "invalid\nerror 5:1 'min_distance' is not used with attenuation points\n"
          "error 6:1 'max_distance' is not used with attenuation points\n");
    CHECK(errors("doppler = 11\n") ==
          "invalid\nerror 4:11 'doppler' must be a number from 0 to 10\n");
    CHECK(errors("doppler = -0.5\n") ==
          "invalid\nerror 4:11 'doppler' must be a number from 0 to 10\n");
    CHECK(errors("cone_inner_degrees = 361\n") ==
          "invalid\nerror 4:22 'cone_inner_degrees' must be a number from 0 to 360\n");
    CHECK(errors("cone_outer_degrees = true\n") ==
          "invalid\nerror 4:22 'cone_outer_degrees' must be a number from 0 to 360\n");
    CHECK(errors("cone_outer_volume_db = 3\n") ==
          "invalid\nerror 4:24 'cone_outer_volume_db' must be a number from -96 to 0\n");
    CHECK(errors("cone_outer_degrees = 90\n") ==
          "invalid\nerror 4:1 'cone_inner_degrees' must not be more than 'cone_outer_degrees' "
          "(the default of each is 360)\n");
    CHECK(errors("doppler = nan\n") ==
          "invalid\nerror 4:11 'doppler' must be a number from 0 to 10\n");
    CHECK(errors("cone_inner_degrees = 90.5\ncone_outer_degrees = 90\n") ==
          "invalid\nerror 4:1 'cone_inner_degrees' must not be more than 'cone_outer_degrees' (the "
          "default of each is 360)\n");
    CHECK(errors("cone_inner_degrees = 90\ncone_outer_degrees = 45\n") ==
          "invalid\nerror 4:1 'cone_inner_degrees' must not be more than 'cone_outer_degrees' (the "
          "default of each is 360)\n");
    CHECK(read("[events.a]\nsounds = ['a.wav']\nspatial = 3\n").diagnostics ==
          "error 3:11 'spatial' must be a table\n");
}

TEST_CASE("event reader warns about an unknown key of a spatial table") {
    const ReadResult result =
        read("[events.a]\nsounds = ['a.wav']\nspatial = { rolloff = 2, doppler = 0.5 }\n");
    CHECK(result.status == "ok");
    CHECK(result.diagnostics == "warning 3:13 unknown key 'rolloff'\n");
    CHECK(result.spatial == "a inverse 1..100 doppler=0.5 cone=360/360/0\n");
}

TEST_CASE("event reader gives an error for more than 64 attenuation points") {
    std::string points = "[[0, 0]";
    for (int distance = 1; distance < 65; ++distance) {
        points += ", [" + std::to_string(distance) + ", -1]";
    }
    const ReadResult result =
        read("[events.a]\nsounds = ['a.wav']\nspatial.attenuation = " + points + "]\n");
    CHECK(result.diagnostics == "error 3:23 'attenuation' can have at most 64 points\n");
}

TEST_CASE("event reader reads how a loop ends") {
    CHECK(loop_exit_of("loop = true") == "pass_end 0.01 ");
    CHECK(loop_exit_of("loop = true\nloop_exit = 'pass_end'") == "pass_end 0.01 ");
    CHECK(loop_exit_of("loop = true\nloop_exit = 'now'") == "now 0.01 ");
    CHECK(loop_exit_of("loop = true\nloop_exit = 'now'\nloop_exit_fade = 0.25") == "now 0.25 ");
    CHECK(loop_exit_of("loop = true\nloop_exit = 'now'\nloop_exit_fade = 0") == "now 0 ");
}

TEST_CASE("event reader checks how a loop ends") {
    CHECK(loop_exit_of("loop = true\nloop_exit = 'soon'") ==
          "error 3:13 'loop_exit' must be 'pass_end' or 'now'\n");
    CHECK(loop_exit_of("loop = true\nloop_exit = 'now'\nloop_exit_fade = 1.5") ==
          "error 4:18 'loop_exit_fade' must be a number from 0 to 1\n");
    CHECK(loop_exit_of("loop = true\nloop_exit = 'now'\nloop_exit_fade = -1") ==
          "error 4:18 'loop_exit_fade' must be a number from 0 to 1\n");
    CHECK(loop_exit_of("loop_exit = 'now'") ==
          "now 0.01 warning 2:1 'loop_exit' does nothing with no 'loop = true'\n");
    CHECK(loop_exit_of("loop = true\nloop_exit_fade = 0.1") ==
          "pass_end 0.1 warning 3:1 'loop_exit_fade' does nothing with no \"loop_exit = 'now'\"\n");
}
