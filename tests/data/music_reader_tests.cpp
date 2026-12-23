// Tests of the music reader module: the [music.NAME] tables of an event file
// in, definitions and diagnostics out.
#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/music_settings.hpp"
#include "core/parameters.hpp"
#include "data/event_reader.hpp"
#include "data/music_reader.hpp"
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

using rakit::audio::ChangeAt;
using rakit::audio::CurvePoint;
using rakit::audio::CurveTarget;
using rakit::audio::Diagnostic;
using rakit::audio::DiagnosticSink;
using rakit::audio::Error;
using rakit::audio::HostAllocator;
using rakit::audio::Severity;
using rakit::audio::data::CurveDefinition;
using rakit::audio::data::EventFileDefinition;
using rakit::audio::data::LayerDefinition;
using rakit::audio::data::LoadMode;
using rakit::audio::data::MusicDefinitions;
using rakit::audio::data::ParamDefinition;
using rakit::audio::data::PieceDefinition;
using rakit::audio::data::read_event_file;
using rakit::audio::data::SectionDefinition;
using rakit::audio::data::TomlDocument;
using rakit::test::CountingAllocator;

namespace {

constexpr rkau_memory_tag test_tag = 4;

void record(void* user_data, const Diagnostic& diagnostic) noexcept {
    auto* text = static_cast<std::string*>(user_data);
    *text += diagnostic.severity == Severity::error ? "error " : "warning ";
    *text += std::to_string(diagnostic.position.line) + ":" +
             std::to_string(diagnostic.position.column) + " ";
    *text += diagnostic.message;
    *text += '\n';
}

std::string place(std::string_view name, rakit::audio::SourcePosition position) {
    return std::string(name) + "@" + std::to_string(position.line) + ":" +
           std::to_string(position.column);
}

std::string number_text(double value) {
    std::array<char, 32> text{};
    std::snprintf(text.data(), text.size(), "%g", value);
    return text.data();
}

const char* mode_text(LoadMode mode) {
    if (mode == LoadMode::stream) {
        return "stream";
    }
    return mode == LoadMode::decoded ? "decoded" : "compressed";
}

// The keys of a change that `section` gives another value than the default.
std::string change_text(const SectionDefinition& section) {
    std::string text;
    switch (section.change_at) {
    case ChangeAt::bar:
        break;
    case ChangeAt::beat:
        text += " at=beat";
        break;
    case ChangeAt::end:
        text += " at=end";
        break;
    case ChangeAt::now:
        text += " at=now";
        break;
    }
    if (section.fade_in_seconds != 0.0) {
        text += " in=" + number_text(section.fade_in_seconds);
    }
    if (section.fade_out_seconds != 0.4) {
        text += " out=" + number_text(section.fade_out_seconds);
    }
    if (!section.loop) {
        text += " once";
    }
    return section.next.empty() ? text : text + " next=" + std::string(section.next);
}

// The curves of `layer`, a layer of `piece`: " PARAM X,Y X,Y" for each one.
std::string curves_text(const MusicDefinitions& music, const PieceDefinition& piece,
                        const LayerDefinition& layer) {
    std::string text;
    for (std::uint32_t index = 0; index < layer.curve_count; ++index) {
        const CurveDefinition& curve = music.curves[layer.first_curve + index];
        CHECK(curve.target == CurveTarget::volume_db);
        text += ' ';
        text += music.params[piece.first_param + curve.param].name;
        for (std::uint32_t point = 0; point < curve.point_count; ++point) {
            const CurvePoint& value = music.points[curve.first_point + point];
            text += " " + number_text(value.x) + "," + number_text(value.y);
        }
    }
    return text;
}

// The pieces of `music`, one line for each piece, parameter, section and layer:
//   NAME@LINE:COLUMN MODE VOLUME bus=BUS@LINE:COLUMN
//    param NAME@LINE:COLUMN MIN..MAX default=VALUE smoothing=SECONDS
//    NAME@LINE:COLUMN BARSxBEATS BPM and the text of change_text()
//     PATH@LINE:COLUMN VOLUME and the text of curves_text()
std::string music_text(const MusicDefinitions& music) {
    std::string text;
    for (const PieceDefinition& piece : music.pieces.span()) {
        text += place(piece.name, piece.position) + " " + mode_text(piece.load) + " " +
                number_text(piece.volume_db) + " bus=" + place(piece.bus, piece.bus_position) +
                "\n";
        for (std::uint32_t index = 0; index < piece.param_count; ++index) {
            const ParamDefinition& param = music.params[piece.first_param + index];
            text += " param " + place(param.name, param.position) + " " + number_text(param.min) +
                    ".." + number_text(param.max) + " default=" + number_text(param.default_value) +
                    " smoothing=" + number_text(param.smoothing_seconds) + "\n";
        }
        for (std::uint32_t index = 0; index < piece.section_count; ++index) {
            const SectionDefinition& section = music.sections[piece.first_section + index];
            text += " " + place(section.name, section.position) + " " +
                    std::to_string(section.bars) + "x" + std::to_string(section.beats_per_bar) +
                    " " + number_text(section.bpm) + change_text(section) + "\n";
            for (std::uint32_t layer = 0; layer < section.layer_count; ++layer) {
                const LayerDefinition& found = music.layers[section.first_layer + layer];
                text += "  " + place(found.sound.path, found.sound.position) + " " +
                        number_text(found.volume_db) + curves_text(music, piece, found) + "\n";
            }
        }
    }
    return text;
}

// The music of an event file and then its diagnostics, or only the diagnostics
// of a file with an error.
std::string read(std::string_view text) {
    CountingAllocator host;
    const HostAllocator allocator(host.interface());
    const auto document = TomlDocument::parse(text, allocator, test_tag);
    if (!document) {
        return "toml error " + std::string(document.error().message.view());
    }
    std::string diagnostics;
    EventFileDefinition file(allocator, test_tag);
    const std::expected<void, Error> result =
        read_event_file(document->root(), DiagnosticSink(&record, &diagnostics), file);
    if (!result) {
        CHECK(result.error() == Error::invalid_file);
        CHECK(!diagnostics.empty());
        return diagnostics;
    }
    return music_text(file.music) + diagnostics;
}

// read() for the keys `keys` of a piece, from line 2 on.
std::string read_piece(std::string_view keys) {
    return read("[music.a]\n" + std::string(keys) + "\n");
}

constexpr std::string_view good_sections = "\nsections.s = { bars = 1, layers = [{sound='a'}] }";

// read() for the keys `keys` of a section, on line 4.
std::string read_section(std::string_view keys) {
    return read("[music.a]\nbpm = 120\n[music.a.sections.s]\n" + std::string(keys) + "\n");
}

// read() for the list `layers` of a section, on line 5.
std::string read_layers(std::string_view layers) {
    return read_section("bars = 1\nlayers = " + std::string(layers));
}

} // namespace

TEST_CASE("music reader gives the pieces, the sections and the layers in file order") {
    CHECK(read("[music.fight]\n"
               "bpm = 120.5\n"
               "beats_per_bar = 3\n"
               "bus = 'music'\n"
               "load = 'decoded'\n"
               "volume_db = -3\n"
               "[music.fight.sections.calm]\n"
               "bars = 8\n"
               "layers = [{ sound = 'calm.ogg' }]\n"
               "[music.fight.sections.battle]\n"
               "bars = 16\n"
               "[[music.fight.sections.battle.layers]]\n"
               "sound = 'drums.ogg'\n"
               "[[music.fight.sections.battle.layers]]\n"
               "sound = 'strings.ogg'\n"
               "volume_db = -6.5\n"
               "[music.menu]\n"
               "bpm = 90\n"
               "sections.main = { bars = 4, layers = [{ sound = 'menu.ogg' }] }\n") ==
          "fight@1:8 decoded -3 bus=music@4:7\n"
          " calm@7:23 8x3 120.5\n"
          "  calm.ogg@9:21 0\n"
          " battle@10:23 16x3 120.5\n"
          "  drums.ogg@13:9 0\n"
          "  strings.ogg@15:9 -6.5\n"
          "menu@17:8 stream 0 bus=@0:0\n"
          " main@19:10 4x4 90\n"
          "  menu.ogg@19:49 0\n");
}

TEST_CASE("music reader keeps the events of the same file") {
    CHECK(read("[events.a]\nsounds = ['a.wav']\n[music.b]\nbpm = 60\n"
               "sections.s = { bars = 1, layers = [{ sound = 'b' }] }\n") ==
          "b@3:8 stream 0 bus=@0:0\n s@5:10 1x4 60\n  b@5:46 0\n");
}

TEST_CASE("music reader lets a section have another tempo, wherever the piece gives its own") {
    CHECK(read("[music.a.sections.fast]\n"
               "bars = 2\n"
               "bpm = 200\n"
               "beats_per_bar = 7\n"
               "layers = [{ sound = 'f' }]\n"
               "[music.a.sections.normal]\n"
               "bars = 2\n"
               "layers = [{ sound = 'n' }]\n"
               "[music.a]\n"
               "bpm = 100\n"
               "beats_per_bar = 5\n") == "a@1:8 stream 0 bus=@0:0\n"
                                         " fast@1:19 2x7 200\n"
                                         "  f@5:21 0\n"
                                         " normal@6:19 2x5 100\n"
                                         "  n@8:21 0\n");
}

TEST_CASE("music reader accepts the limits of each number") {
    CHECK(read("[music.a]\nbpm = 20\nbeats_per_bar = 16\nvolume_db = 24\n"
               "[music.a.sections.s]\nbars = 1024\nlayers = [{ sound = 'a', volume_db = -96 }]\n"
               "[music.b]\nbpm = 400\nbeats_per_bar = 1\nvolume_db = -96\n"
               "[music.b.sections.s]\nbars = 2\nlayers = [{ sound = 'b', volume_db = 24 }]\n") ==
          "a@1:8 stream 24 bus=@0:0\n s@5:19 1024x16 20\n  a@7:21 -96\n"
          "b@8:8 stream -96 bus=@0:0\n s@12:19 2x1 400\n  b@14:21 24\n");
}

TEST_CASE("music reader gives an error for a bad value of a piece") {
    const std::string sections(good_sections);
    CHECK(read("music = 1\n") == "error 1:9 'music' must be a table\n");
    CHECK(read("[music]\na = 1\n") == "error 2:5 the piece of music 'a' must be a table\n");
    CHECK(read("[music.'']\nbpm = 60" + sections) ==
          "error 1:8 the name of a piece of music cannot be empty\n");
    for (const std::string_view bpm : {"19.9", "400.1", "'fast'", "nan"}) {
        CHECK(read_piece("bpm = " + std::string(bpm) + sections) ==
              "error 2:7 'bpm' must be a number from 20 to 400\n");
    }
    for (const std::string_view beats : {"0", "17", "-1", "4.0", "'4'"}) {
        CHECK(read_piece("bpm = 60\nbeats_per_bar = " + std::string(beats) + sections) ==
              "error 3:17 'beats_per_bar' must be a whole number from 1 to 16\n");
    }
    for (const std::string_view volume : {"-96.1", "24.1", "'loud'"}) {
        CHECK(read_piece("bpm = 60\nvolume_db = " + std::string(volume) + sections) ==
              "error 3:13 'volume_db' must be a number from -96 to 24\n");
    }
    CHECK(read_piece("bpm = 60\nload = 'fast'" + sections) ==
          "error 3:8 'load' must be \"compressed\", \"decoded\" or \"stream\"\n");
    CHECK(read_piece("bpm = 60\nbus = 1" + sections) == "error 3:7 'bus' must be a string\n");
}

TEST_CASE("music reader gives an error for a piece without a tempo or sections") {
    CHECK(read_piece("load = 'stream'") == "error 1:8 the piece of music 'a' needs 'bpm'\n"
                                           "error 1:8 the piece of music 'a' needs 'sections'\n");
    CHECK(read_piece("bpm = 60\nsections = 1") ==
          "error 3:12 'sections' must have one or more tables\n");
    CHECK(read_piece("bpm = 60\nsections = {}") ==
          "error 3:12 'sections' must have one or more tables\n");
}

TEST_CASE("music reader gives an error for a bad section") {
    CHECK(read_piece("bpm = 60\nsections.s = 1") == "error 3:14 the section 's' must be a table\n");
    CHECK(read("[music.a]\nbpm = 60\n[music.a.sections.'']\nbars = 1\nlayers = [{sound='a'}]\n") ==
          "error 3:19 a section name cannot be empty\n");
    CHECK(read_section("") == "error 3:19 the section 's' needs 'bars'\n"
                              "error 3:19 the section 's' needs 'layers'\n");
    for (const std::string_view bars : {"0", "1025", "1.5", "'8'"}) {
        CHECK(read_section("bars = " + std::string(bars) + "\nlayers = [{sound='a'}]") ==
              "error 4:8 'bars' must be a whole number from 1 to 1024\n");
    }
    CHECK(read_section("bars = 1\nbpm = 10\nlayers = [{sound='a'}]") ==
          "error 5:7 'bpm' must be a number from 20 to 400\n");
}

TEST_CASE("music reader gives an error for a section that is shorter than a stream can loop") {
    // One beat at 240 beats per minute takes 0.25 seconds.
    CHECK(read_section("bars = 1\nbeats_per_bar = 1\nbpm = 240.1\nlayers = [{sound='a'}]") ==
          "error 3:19 the section 's' must take 0.25 seconds or more\n");
    CHECK(read_section("bars = 1\nbeats_per_bar = 1\nbpm = 240\nlayers = [{sound='a'}]") ==
          "a@1:8 stream 0 bus=@0:0\n s@3:19 1x1 240\n  a@7:18 0\n");
}

TEST_CASE("music reader gives an error for bad layers") {
    CHECK(read_layers("'a.ogg'") == "error 5:10 'layers' must be a list of one or more tables\n");
    CHECK(read_layers("[]") == "error 5:10 'layers' must be a list of one or more tables\n");
    CHECK(read_layers("['a.ogg']") == "error 5:11 a layer must be a table\n");
    CHECK(read_layers("[{ volume_db = 1 }]") == "error 5:11 a layer needs 'sound'\n");
    CHECK(read_layers("[{ sound = '' }]") ==
          "error 5:21 'sound' must be the path of a sound file\n");
    CHECK(read_layers("[{ sound = ['a'] }]") ==
          "error 5:21 'sound' must be the path of a sound file\n");
    CHECK(read_layers("[{ sound = 'a', volume_db = 25 }]") ==
          "error 5:38 'volume_db' must be a number from -96 to 24\n");
}

TEST_CASE("music reader gives how the music goes to a section and leaves it") {
    const auto keys = [](std::string_view text) {
        return read_section("bars = 1\nlayers = [{sound='a'}]\n" + std::string(text));
    };
    const std::string section = "a@1:8 stream 0 bus=@0:0\n s@3:19 1x4 120";
    const std::string layer = "\n  a@5:18 0\n";
    CHECK(keys("change_at = 'bar'\nfade_in = 0\nfade_out = 0.4\nloop = true") == section + layer);
    CHECK(keys("change_at = 'beat'") == section + " at=beat" + layer);
    CHECK(keys("change_at = 'end'") == section + " at=end" + layer);
    CHECK(keys("change_at = 'now'") == section + " at=now" + layer);
    CHECK(keys("fade_in = 1.5\nfade_out = 0") == section + " in=1.5 out=0" + layer);
    CHECK(keys("loop = false") == section + " once" + layer);
}

TEST_CASE("music reader lets a section go on with each section of its piece") {
    CHECK(read("[music.a]\nbpm = 60\n"
               "sections.intro = { bars = 1, layers = [{ sound = 'a' }], next = 'main' }\n"
               "sections.main = { bars = 1, layers = [{ sound = 'a' }], next = 'main' }\n"
               "sections.out = { bars = 1, layers = [{ sound = 'a' }], loop = false, "
               "next = 'intro' }\n") == "a@1:8 stream 0 bus=@0:0\n"
                                        " intro@3:10 1x4 60 once next=main\n  a@3:50 0\n"
                                        " main@4:10 1x4 60 once next=main\n  a@4:49 0\n"
                                        " out@5:10 1x4 60 once next=intro\n  a@5:48 0\n");
}

TEST_CASE("music reader gives an error for a bad change to a section") {
    const auto keys = [](std::string_view text) {
        return read_section("bars = 1\nlayers = [{sound='a'}]\n" + std::string(text));
    };
    for (const std::string_view value : {"'half'", "''", "1"}) {
        CHECK(keys("change_at = " + std::string(value)) ==
              "error 6:13 'change_at' must be 'bar', 'beat', 'end' or 'now'\n");
    }
    for (const std::string_view value : {"-0.1", "inf", "nan", "'slow'"}) {
        CHECK(keys("fade_in = " + std::string(value)) ==
              "error 6:11 'fade_in' must be a number of seconds, 0 or more\n");
        CHECK(keys("fade_out = " + std::string(value)) ==
              "error 6:12 'fade_out' must be a number of seconds, 0 or more\n");
    }
    CHECK(keys("loop = 0") == "error 6:8 'loop' must be true or false\n");
    CHECK(keys("next = 1") == "error 6:8 'next' must be the name of a section\n");
    CHECK(keys("next = ''") == "error 6:8 'next' must be the name of a section\n");
    CHECK(keys("next = 'S'") == "error 6:8 the piece of music has no section 'S'\n");
    CHECK(keys("next = 's'\nloop = true") ==
          "error 7:8 a section with 'next' plays once: 'loop' cannot be true\n");
    // A section of another piece.
    CHECK(read("[music.a]\nbpm = 60\n"
               "sections.s = { bars = 1, layers = [{ sound = 'a' }] }\n"
               "[music.b]\nbpm = 60\n"
               "sections.t = { bars = 1, layers = [{ sound = 'a' }], next = 's' }\n") ==
          "error 6:61 the piece of music has no section 's'\n");
}

TEST_CASE("music reader gives the parameters of a piece and the curves of its layers") {
    // The curves name parameters that come later in the file.
    CHECK(read("[music.a.sections.s]\n"
               "bars = 1\n"
               "[[music.a.sections.s.layers]]\n"
               "sound = 'calm'\n"
               "[[music.a.sections.s.layers]]\n"
               "sound = 'drums'\n"
               "volume_db = -3\n"
               "[[music.a.sections.s.layers.curves]]\n"
               "param = 'danger'\n"
               "target = 'volume_db'\n"
               "points = [[0, -96], [0.5, 0]]\n"
               "[[music.a.sections.s.layers.curves]]\n"
               "param = 'speed'\n"
               "target = 'volume_db'\n"
               "points = [[10, 24]]\n"
               "[music.a]\n"
               "bpm = 60\n"
               "[music.a.params.speed]\n"
               "range = [5, 10]\n"
               "[music.a.params.danger]\n"
               "range = [0, 1]\n"
               "default = 0.25\n"
               "smoothing = 2\n"
               "[music.b]\n"
               "bpm = 60\n"
               "params.danger = { range = [0, 4] }\n"
               "[music.b.sections.s]\n"
               "bars = 1\n"
               "layers = [{ sound = 'b', curves = [{ param = 'danger', target = 'volume_db', "
               "points = [[4, 1]] }] }]\n") == "a@1:8 stream 0 bus=@0:0\n"
                                               " param speed@18:17 5..10 default=5 smoothing=0\n"
                                               " param danger@20:17 0..1 default=0.25 smoothing=2\n"
                                               " s@1:19 1x4 60\n"
                                               "  calm@4:9 0\n"
                                               "  drums@6:9 -3 danger 0,-96 0.5,0 speed 10,24\n"
                                               "b@24:8 stream 0 bus=@0:0\n"
                                               " param danger@26:8 0..4 default=0 smoothing=0\n"
                                               " s@27:19 1x4 60\n"
                                               "  b@29:21 0 danger 4,1\n");
}

TEST_CASE("music reader gives an error for a bad parameter or a bad curve") {
    const std::string sections(good_sections);
    CHECK(read_piece("bpm = 60\nparams = 1" + sections) == "error 3:10 'params' must be a table\n");
    CHECK(read_piece("bpm = 60\nparams.p = { range = [1, 0] }" + sections) ==
          "error 3:22 the first value of 'range' must be less than the second\n");
    CHECK(read_piece("bpm = 60\nparams.p = { smoothing = 1 }" + sections) ==
          "error 3:8 the parameter 'p' needs 'range'\n");
    CHECK(read_piece("bpm = 60\nparams.p = { range = [0, 1], values = ['a'] }" + sections) ==
          "error 3:30 a parameter of a piece of music needs 'range': it cannot have 'values'\n");
    CHECK(read_piece("bpm = 60\nparams.p = { values = ['a', 'b'] }" + sections) ==
          "error 3:14 a parameter of a piece of music needs 'range': it cannot have 'values'\n");
    std::string params = "bpm = 60\n";
    for (int param = 0; param < 8; ++param) {
        params += "params.p" + std::to_string(param) + " = { range = [0, 1] }\n";
    }
    CHECK(read_piece(params + sections).starts_with("a@1:8"));
    CHECK(read_piece(params + "params.more = { range = [0, 1] }" + sections) ==
          "error 11:8 a piece of music can have at most 8 parameters\n");

    // The curves of a layer, on line 5.
    const auto curves = [](std::string_view text) {
        return read("[music.a]\nbpm = 60\nparams.p = { range = [0, 1] }\n[music.a.sections.s]\n"
                    "layers = [{ sound = 'a', curves = " +
                    std::string(text) + " }]\nbars = 1\n");
    };
    CHECK(curves("1") == "error 5:35 'curves' must be a list of tables\n");
    CHECK(curves("[{ param = 'q', target = 'volume_db', points = [[0, 0]] }]") ==
          "error 5:46 'param' must be the name of a parameter of the piece of music\n");
    CHECK(curves("[{ param = 'p', target = 'low_pass_hz', points = [[0, 100]] }]") ==
          "error 5:60 'target' must be 'volume_db': a layer has no other target\n");
    CHECK(curves("[{ param = 'p', target = 'volume_db', points = [[0, 25]] }]") ==
          "error 5:83 each y of 'points' must be from -96 to 24\n");
    CHECK(curves("[{ param = 'p', target = 'volume_db', points = [[2, 0]] }]") ==
          "error 5:83 each x of 'points' must be in the range of 'p'\n");
    std::string many = "[";
    for (int curve = 0; curve < 16; ++curve) {
        many += "{ param = 'p', target = 'volume_db', points = [[0, 0]] },\n";
    }
    CHECK(curves(many + "]").starts_with("a@1:8"));
    CHECK(curves(many + "{ param = 'p', target = 'volume_db', points = [[0, 0]] }]") ==
          "error 21:1 a layer can have at most 16 curves\n");
}

TEST_CASE("music reader takes at most 8 layers and 32 sections") {
    std::string layers;
    for (int layer = 0; layer < 8; ++layer) {
        layers += "{sound='a'},";
    }
    CHECK(read_layers("[" + layers + "]").starts_with("a@1:8"));
    CHECK(read_layers("[" + layers + "\n{sound='a'}]") ==
          "error 6:1 a section can have at most 8 layers\n");

    std::string sections = "bpm = 60\n";
    for (int section = 0; section < 32; ++section) {
        sections += "sections.s" + std::to_string(section) + " = {bars=1,layers=[{sound='a'}]}\n";
    }
    CHECK(read_piece(sections).starts_with("a@1:8"));
    CHECK(read_piece(sections + "sections.more = {bars=1,layers=[{sound='a'}]}") ==
          "error 35:10 a piece of music can have at most 32 sections\n");
}

TEST_CASE("music reader warns about unknown keys and an empty bus name") {
    CHECK(read("[music.a]\n"
               "bpm = 60\n"
               "tempo = 1\n"
               "bus = ''\n"
               "[music.a.sections.s]\n"
               "bars = 1\n"
               "bar = 1\n"
               "layers = [{ sound = 'a', volume = 1 }]\n") ==
          "a@1:8 stream 0 bus=@0:0\n"
          " s@5:19 1x4 60\n"
          "  a@8:21 0\n"
          "warning 3:1 unknown key 'tempo'\n"
          "warning 4:7 the bus name is empty; the music plays on the master bus\n"
          "warning 7:1 unknown key 'bar'\n"
          "warning 8:26 unknown key 'volume'\n");
}
