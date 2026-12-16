// Tests of the mix reader module: TOML values in, the bus tree and
// diagnostics out.
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "data/mix_reader.hpp"
#include "data/toml.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"

#include <array>
#include <cstddef>
#include <cstdio>
#include <expected>
#include <string>
#include <string_view>

using rakit::audio::Diagnostic;
using rakit::audio::DiagnosticSink;
using rakit::audio::Error;
using rakit::audio::HostAllocator;
using rakit::audio::Severity;
using rakit::audio::data::BusDefinition;
using rakit::audio::data::DuckingDefinition;
using rakit::audio::data::MixDefinition;
using rakit::audio::data::read_mix_file;
using rakit::audio::data::SendDefinition;
using rakit::audio::data::TomlDocument;
using rakit::test::CountingAllocator;

namespace {

constexpr rkau_memory_tag test_tag = 4;

// The result of a read: one line for each bus, "NAME@LINE:COLUMN
// parent=NAME volume=DB low=HZ high=HZ"; one line for each send, "BUS ->
// TARGET DB"; one line for each reverb, "BUS DECAY/SIZE/DAMPING/PRE-DELAY";
// one line for each ducking rule, "WHEN > TARGET AMOUNT/ATTACK/RELEASE"; one
// line for the limiter,
// "limiter=CEILING/RELEASE" or "limiter=none"; the diagnostics as
// "warning|error LINE:COLUMN MESSAGE" lines; and "ok" or "invalid".
struct ReadResult {
    std::string buses;
    std::string sends;
    std::string reverbs;
    std::string ducking;
    std::string limiter;
    std::string diagnostics;
    std::string status;
};

void record(void* user_data, const Diagnostic& diagnostic) noexcept {
    auto* text = static_cast<std::string*>(user_data);
    *text += diagnostic.severity == Severity::error ? "error " : "warning ";
    *text += std::to_string(diagnostic.position.line) + ":" +
             std::to_string(diagnostic.position.column) + " ";
    *text += diagnostic.message;
    *text += '\n';
}

std::string number_text(double value) {
    std::array<char, 32> text{};
    std::snprintf(text.data(), text.size(), "%g", value);
    return text.data();
}

ReadResult read(std::string_view text, double sample_rate = 48000.0,
                CountingAllocator* allocator = nullptr) {
    CountingAllocator own_allocator;
    CountingAllocator& used = allocator != nullptr ? *allocator : own_allocator;
    const rkau_allocator callbacks = used.interface();
    const HostAllocator host(callbacks);
    const auto document = TomlDocument::parse(text, host, test_tag);
    if (!document) {
        ReadResult failed;
        failed.status = "toml error";
        return failed;
    }
    ReadResult result;
    const DiagnosticSink sink(&record, &result.diagnostics);
    MixDefinition mix(host, test_tag);
    const std::expected<void, Error> read_result =
        read_mix_file(document->root(), sample_rate, sink, mix);
    if (read_result) {
        for (const BusDefinition& bus : mix.buses.span()) {
            result.buses +=
                std::string(bus.name) + "@" + std::to_string(bus.position.line) + ":" +
                std::to_string(bus.position.column) + " parent=" +
                (bus.parent == BusDefinition::no_parent ? std::string("none")
                                                        : std::string(mix.buses[bus.parent].name)) +
                " volume=" + number_text(bus.volume_db) + " low=" + number_text(bus.low_pass_hz) +
                " high=" + number_text(bus.high_pass_hz) + "\n";
            for (const SendDefinition& send :
                 mix.sends.span().subspan(bus.first_send, bus.send_count)) {
                result.sends += std::string(bus.name) + " -> " +
                                std::string(mix.buses[send.target].name) + " " +
                                number_text(send.level_db) + "\n";
            }
            if (bus.has_reverb) {
                result.reverbs +=
                    std::string(bus.name) + " " + number_text(bus.reverb.decay_seconds) + "/" +
                    number_text(bus.reverb.room_size) + "/" + number_text(bus.reverb.damping) +
                    "/" + number_text(bus.reverb.pre_delay_ms) + "\n";
            }
        }
        for (const DuckingDefinition& rule : mix.ducking.span()) {
            result.ducking += std::string(mix.buses[rule.when].name) + " > " +
                              std::string(mix.buses[rule.target].name) + " " +
                              number_text(rule.amount_db) + "/" + number_text(rule.attack_ms) +
                              "/" + number_text(rule.release_ms) + "\n";
        }
        result.limiter = mix.has_limiter ? "limiter=" + number_text(mix.limiter.ceiling_db) + "/" +
                                               number_text(mix.limiter.release_ms)
                                         : std::string("limiter=none");
    }
    if (read_result) {
        result.status = "ok";
    } else {
        result.status = read_result.error() == Error::invalid_file ? "invalid" : "out of memory";
    }
    return result;
}

// The status and the diagnostics of a read.
std::string problems_of(std::string_view text) {
    const ReadResult result = read(text);
    return result.status + "\n" + result.diagnostics;
}

// A chain of `count` buses below master: b1 under master, b2 under b1, ...
std::string chain(int count) {
    std::string text;
    for (int index = 1; index <= count; ++index) {
        text += "[bus.b" + std::to_string(index) + "]\nparent = '" +
                (index == 1 ? std::string("master") : "b" + std::to_string(index - 1)) + "'\n";
    }
    return text;
}

} // namespace

TEST_CASE("mix reader gives only the master bus for a file with no buses") {
    const ReadResult result = read("");
    CHECK(result.status == "ok");
    CHECK(result.buses == "master@0:0 parent=none volume=0 low=0 high=0\n");
    CHECK(result.limiter == "limiter=none");
    CHECK(result.diagnostics.empty());
}

TEST_CASE("mix reader gives the bus tree with parents first, by level and in file order") {
    const ReadResult result = read("[bus.footsteps]\n"
                                   "parent = 'sfx'\n"
                                   "volume_db = -3\n"
                                   "[bus.music]\n"
                                   "volume_db = -6.5\n"
                                   "low_pass_hz = 8000\n"
                                   "[bus.sfx]\n"
                                   "high_pass_hz = 80.5\n"
                                   "[bus.master]\n"
                                   "volume_db = 2\n");
    CHECK(result.status == "ok");
    CHECK(result.buses == "master@9:6 parent=none volume=2 low=0 high=0\n"
                          "music@4:6 parent=master volume=-6.5 low=8000 high=0\n"
                          "sfx@7:6 parent=master volume=0 low=0 high=80.5\n"
                          "footsteps@1:6 parent=sfx volume=-3 low=0 high=0\n");
    CHECK(result.diagnostics.empty());
}

TEST_CASE("mix reader reads the limiter of the master bus with its defaults") {
    CHECK(read("[bus.master.limiter]\n").limiter == "limiter=-1/100");
    CHECK(read("[bus.master.limiter]\nceiling_db = -3\nrelease_ms = 250\n").limiter ==
          "limiter=-3/250");
    CHECK(read("[bus.master]\nlimiter = { ceiling_db = -0.5 }\n").limiter == "limiter=-0.5/100");
}

TEST_CASE("mix reader warns about unknown keys and keeps the mix") {
    const ReadResult result = read("snapshots = 1\n"
                                   "[bus.music]\n"
                                   "volume = -6\n"
                                   "[bus.master.limiter]\n"
                                   "attack_ms = 1\n");
    CHECK(result.status == "ok");
    CHECK(result.diagnostics == "warning 1:1 unknown key 'snapshots'\n"
                                "warning 3:1 unknown key 'volume'\n"
                                "warning 5:1 unknown key 'attack_ms'\n");
}

TEST_CASE("mix reader gives an error with a place for an unknown parent bus") {
    CHECK(problems_of("[bus.footsteps]\nparent = 'sfx'\n") ==
          "invalid\nerror 2:10 unknown parent bus 'sfx'\n");
}

TEST_CASE("mix reader gives an error for a loop of parents") {
    CHECK(problems_of("[bus.a]\nparent = 'b'\n[bus.b]\nparent = 'a'\n[bus.c]\nparent = 'a'\n") ==
          "invalid\n"
          "error 2:10 the parents of the bus 'a' make a loop\n"
          "error 4:10 the parents of the bus 'b' make a loop\n");
    CHECK(problems_of("[bus.a]\nparent = 'a'\n") ==
          "invalid\nerror 2:10 the parents of the bus 'a' make a loop\n");
}

TEST_CASE("mix reader reads a ducking rule of buses in a loop of parents") {
    CHECK(problems_of("[bus.a]\nparent = 'b'\n[bus.b]\nparent = 'a'\n[bus.music]\n"
                      "[[ducking]]\nwhen = 'a'\ntarget = 'music'\namount_db = 6\n") ==
          "invalid\n"
          "error 2:10 the parents of the bus 'a' make a loop\n"
          "error 4:10 the parents of the bus 'b' make a loop\n");
}

TEST_CASE("mix reader accepts 16 levels and gives an error for 17") {
    CHECK(read(chain(15)).status == "ok");
    CHECK(problems_of(chain(17)) ==
          "invalid\nerror 31:6 the bus 'b16' is more than 16 levels deep\n");
}

TEST_CASE("mix reader accepts 256 buses and gives an error for 257") {
    std::string text;
    for (int index = 1; index <= 255; ++index) {
        text += "bus.b" + std::to_string(index) + ".volume_db = 0\n";
    }
    CHECK(read(text).status == "ok");
    // The master bus does not count twice when the file names it.
    CHECK(read(text + "[bus.master]\nvolume_db = -1\n").status == "ok");
    text += "bus.too_many.volume_db = 0\n";
    CHECK(problems_of(text) == "invalid\nerror 256:5 a mix can have at most 256 buses\n");
}

TEST_CASE("mix reader gives an error for a parent of the master bus") {
    CHECK(problems_of("[bus.master]\nparent = 'music'\n[bus.music]\n") ==
          "invalid\nerror 2:10 the master bus has no parent\n");
}

TEST_CASE("mix reader gives an error for a limiter on a bus other than master") {
    CHECK(problems_of("[bus.music.limiter]\n") ==
          "invalid\nerror 1:1 only the master bus can have a limiter\n");
}

TEST_CASE("mix reader gives an error with a place for values of the wrong type or range") {
    CHECK(problems_of("bus = 1\n") == "invalid\nerror 1:7 'bus' must be a table\n");
    CHECK(problems_of("bus.music = 1\n") ==
          "invalid\nerror 1:13 the bus 'music' must be a table\n");
    CHECK(problems_of("[bus.'']\n") == "invalid\nerror 1:6 a bus name cannot be empty\n");
    CHECK(problems_of("[bus.a]\nparent = 3\n") ==
          "invalid\nerror 2:10 'parent' must be the name of a bus\n");
    CHECK(problems_of("[bus.a]\nvolume_db = 25\n[bus.b]\nvolume_db = -97\n[bus.c]\n"
                      "volume_db = 'loud'\n[bus.d]\nvolume_db = nan\n") ==
          "invalid\n"
          "error 2:13 'volume_db' must be a number from -96 to 24\n"
          "error 4:13 'volume_db' must be a number from -96 to 24\n"
          "error 6:13 'volume_db' must be a number from -96 to 24\n"
          "error 8:13 'volume_db' must be a number from -96 to 24\n");
    CHECK(problems_of("[bus.master]\nlimiter = true\n") ==
          "invalid\nerror 2:11 'limiter' must be a table\n");
    CHECK(problems_of("[bus.master.limiter]\nceiling_db = 0.5\nrelease_ms = 0\n") ==
          "invalid\n"
          "error 2:14 'ceiling_db' must be a number from -60 to 0\n"
          "error 3:14 'release_ms' must be a number from 1 to 10000\n");
    CHECK(problems_of("[bus.master.limiter]\nceiling_db = -61\nrelease_ms = 10001\n") ==
          "invalid\n"
          "error 2:14 'ceiling_db' must be a number from -60 to 0\n"
          "error 3:14 'release_ms' must be a number from 1 to 10000\n");
}

TEST_CASE("mix reader limits the filter cutoffs from 10 Hz to 0.45 times the sample rate") {
    const ReadResult edges = read("[bus.a]\nlow_pass_hz = 10\nhigh_pass_hz = 21600\n");
    CHECK(edges.status == "ok");
    CHECK(edges.buses.contains("a@1:6 parent=master volume=0 low=10 high=21600"));
    CHECK(problems_of("[bus.a]\nlow_pass_hz = 9.99\nhigh_pass_hz = 21600.5\n") ==
          "invalid\n"
          "error 2:15 'low_pass_hz' must be a number from 10 to 0.45 times the sample rate\n"
          "error 3:16 'high_pass_hz' must be a number from 10 to 0.45 times the sample rate\n");
    // At 22,050 frames per second, the highest cutoff is 9922.5 Hz.
    CHECK(read("[bus.a]\nlow_pass_hz = 9922.5\n", 22050.0).status == "ok");
    CHECK(read("[bus.a]\nlow_pass_hz = 9923\n", 22050.0).status == "invalid");
}

TEST_CASE("mix reader gives the sends of each bus with their level") {
    const ReadResult result = read("[bus.sfx.sends]\n"
                                   "hall = -12\n"
                                   "cave = 24\n"
                                   "[bus.hall]\n"
                                   "[bus.dialog]\n"
                                   "sends = { hall = -96.0 }\n"
                                   "[bus.cave]\n");
    CHECK(result.status == "ok");
    CHECK(result.diagnostics.empty());
    CHECK(result.sends == "sfx -> hall -12\nsfx -> cave 24\ndialog -> hall -96\n");
}

TEST_CASE("mix reader puts each bus after the targets of its sends") {
    // "hall" has the same parent as "sfx", "steps" is below "sfx", and
    // "hall" sends to "echo", which is below "late".
    const ReadResult result = read("[bus.sfx]\nsends = { hall = -6 }\n"
                                   "[bus.steps]\nparent = 'sfx'\n"
                                   "[bus.music]\n"
                                   "[bus.hall]\nsends = { echo = -3 }\n"
                                   "[bus.echo]\nparent = 'late'\n"
                                   "[bus.late]\n");
    CHECK(result.status == "ok");
    CHECK(result.buses == "master@0:0 parent=none volume=0 low=0 high=0\n"
                          "music@5:6 parent=master volume=0 low=0 high=0\n"
                          "late@10:6 parent=master volume=0 low=0 high=0\n"
                          "echo@8:6 parent=late volume=0 low=0 high=0\n"
                          "hall@6:6 parent=master volume=0 low=0 high=0\n"
                          "sfx@1:6 parent=master volume=0 low=0 high=0\n"
                          "steps@3:6 parent=sfx volume=0 low=0 high=0\n");
    CHECK(result.sends == "hall -> echo -3\nsfx -> hall -6\n");
}

TEST_CASE("mix reader allows a send to a bus above the bus, and a chain through all buses") {
    CHECK(read("[bus.sfx]\nsends = { master = -6 }\n").status == "ok");
    std::string text;
    for (int index = 1; index <= 254; ++index) {
        text += "bus.b" + std::to_string(index) + ".sends.b" + std::to_string(index + 1) + " = 0\n";
    }
    const ReadResult result = read(text + "[bus.b255]\n");
    CHECK(result.status == "ok");
    CHECK(result.buses.contains("low=0 high=0\nb255@255:6 "));
    CHECK(result.buses.ends_with("b1@1:5 parent=master volume=0 low=0 high=0\n"));
}

TEST_CASE("mix reader gives an error with a place for a wrong send") {
    CHECK(problems_of("[bus.sfx.sends]\nhall = -6\n") ==
          "invalid\nerror 2:1 unknown bus 'hall' in the sends of the bus 'sfx'\n");
    CHECK(problems_of("[bus.sfx]\nsends = -6\n") == "invalid\nerror 2:9 'sends' must be a table\n");
    CHECK(problems_of("[bus.hall]\n[bus.a]\nsends = { hall = 24.5 }\n[bus.b]\n"
                      "sends = { hall = 'loud' }\n[bus.c]\nsends = { hall = -96.5 }\n") ==
          "invalid\n"
          "error 3:18 'hall' must be a number from -96 to 24\n"
          "error 5:18 'hall' must be a number from -96 to 24\n"
          "error 7:18 'hall' must be a number from -96 to 24\n");
    CHECK(problems_of("[bus.master]\nsends = { hall = -6 }\n[bus.hall]\n") ==
          "invalid\nerror 2:9 the master bus cannot have sends\n");
}

TEST_CASE("mix reader gives an error for each send in a loop, also through a parent") {
    CHECK(problems_of("[bus.a]\nsends = { a = 0 }\n") ==
          "invalid\nerror 2:11 the send from 'a' to 'a' makes a loop\n");
    // "clear" sends into the loop, but is not a part of it.
    CHECK(problems_of("[bus.a]\nsends = { b = 0 }\n[bus.b]\nsends = { a = 0 }\n"
                      "[bus.clear]\nsends = { a = 0 }\n") ==
          "invalid\n"
          "error 2:11 the send from 'a' to 'b' makes a loop\n"
          "error 4:11 the send from 'b' to 'a' makes a loop\n");
    // The output of "steps" goes to "sfx".
    CHECK(problems_of("[bus.sfx]\nsends = { steps = 0 }\n[bus.steps]\nparent = 'sfx'\n") ==
          "invalid\nerror 2:11 the send from 'sfx' to 'steps' makes a loop\n");
    // A loop of three sends, and one through two parents.
    CHECK(problems_of("[bus.a]\nsends.b = 0\n[bus.b]\nsends.c = 0\n[bus.c]\nsends.a = 0\n") ==
          "invalid\n"
          "error 2:7 the send from 'a' to 'b' makes a loop\n"
          "error 4:7 the send from 'b' to 'c' makes a loop\n"
          "error 6:7 the send from 'c' to 'a' makes a loop\n");
    CHECK(problems_of("[bus.a]\nsends.c = 0\n[bus.b]\nparent = 'a'\n[bus.c]\nparent = 'b'\n") ==
          "invalid\nerror 2:7 the send from 'a' to 'c' makes a loop\n");
}

TEST_CASE("mix reader reads the reverb of a bus with its defaults") {
    CHECK(read("[bus.hall.reverb]\n").reverbs == "hall 1.5/0.5/0.5/10\n");
    CHECK(read("[bus.hall.reverb]\ndecay_seconds = 20\nroom_size = 1\ndamping = 0\n"
               "pre_delay_ms = 200\n[bus.box]\nreverb = { decay_seconds = 0.1, room_size = 0, "
               "damping = 1, pre_delay_ms = 0 }\n[bus.dry]\n")
              .reverbs == "hall 20/1/0/200\nbox 0.1/0/1/0\n");
    CHECK(problems_of("[bus.hall.reverb]\nmix = 0.5\n") == "ok\nwarning 2:1 unknown key 'mix'\n");
}

TEST_CASE("mix reader gives an error with a place for a wrong reverb") {
    CHECK(problems_of("[bus.hall]\nreverb = true\n") ==
          "invalid\nerror 2:10 'reverb' must be a table\n");
    CHECK(problems_of("[bus.master.reverb]\n") ==
          "invalid\nerror 1:1 the master bus cannot have a reverb: a reverb bus plays no dry "
          "sound\n");
    CHECK(problems_of("[bus.a.reverb]\ndecay_seconds = 0.05\nroom_size = -0.1\n"
                      "damping = -0.1\npre_delay_ms = -1\n[bus.b.reverb]\n"
                      "decay_seconds = 20.5\nroom_size = 1.1\ndamping = 1.1\n"
                      "pre_delay_ms = 201\n") ==
          "invalid\n"
          "error 2:17 'decay_seconds' must be a number from 0.1 to 20\n"
          "error 3:13 'room_size' must be a number from 0 to 1\n"
          "error 4:11 'damping' must be a number from 0 to 1\n"
          "error 5:16 'pre_delay_ms' must be a number from 0 to 200\n"
          "error 7:17 'decay_seconds' must be a number from 0.1 to 20\n"
          "error 8:13 'room_size' must be a number from 0 to 1\n"
          "error 9:11 'damping' must be a number from 0 to 1\n"
          "error 10:16 'pre_delay_ms' must be a number from 0 to 200\n");
}

TEST_CASE("mix reader reads the ducking rules with their defaults") {
    // The sends change the order of the buses; the rules name the same ones.
    const ReadResult result = read("[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                                   "amount_db = 12\n"
                                   "[[ducking]]\nwhen = 'steps'\ntarget = 'music'\n"
                                   "amount_db = 96\nattack_ms = 0\nrelease_ms = 10000\n"
                                   "[bus.dialog]\nsends = { music = -6 }\n[bus.steps]\n"
                                   "parent = 'sfx'\n[bus.sfx]\n[bus.music]\n");
    CHECK(result.status == "ok");
    CHECK(result.diagnostics.empty());
    CHECK(result.ducking == "dialog > music 12/100/500\nsteps > music 96/0/10000\n");
}

TEST_CASE("mix reader gives an error with a place for a wrong ducking rule") {
    constexpr std::string_view buses = "[bus.a]\n[bus.b]\n";
    const auto problems = [&](std::string_view rules) {
        return problems_of(std::string(buses) + std::string(rules));
    };
    CHECK(problems("[ducking]\nwhen = 'a'\n") ==
          "invalid\nerror 3:1 'ducking' must be a list of tables: write [[ducking]]\n");
    CHECK(problems_of("ducking = [1]\n") == "invalid\nerror 1:12 a ducking rule must be a table\n");
    CHECK(problems("[[ducking]]\n") == "invalid\n"
                                       "error 3:1 a ducking rule needs the key 'when'\n"
                                       "error 3:1 a ducking rule needs the key 'target'\n"
                                       "error 3:1 a ducking rule needs the key 'amount_db'\n");
    CHECK(problems("[[ducking]]\nwhen = 'x'\ntarget = 1\namount_db = -12\n") ==
          "invalid\n"
          "error 4:8 unknown bus 'x' in a ducking rule\n"
          "error 5:10 'target' must be the name of a bus\n"
          "error 6:13 'amount_db' must be a number from 0 to 96\n");
    CHECK(problems("[[ducking]]\nwhen = 'a'\ntarget = 'b'\namount_db = 97\n"
                   "attack_ms = -1\nrelease_ms = 10001\n[[ducking]]\nwhen = 'a'\n"
                   "target = 'b'\namount_db = 1\nattack_ms = 10001\nrelease_ms = -1\n") ==
          "invalid\n"
          "error 6:13 'amount_db' must be a number from 0 to 96\n"
          "error 7:13 'attack_ms' must be a number from 0 to 10000\n"
          "error 8:14 'release_ms' must be a number from 0 to 10000\n"
          "error 13:13 'attack_ms' must be a number from 0 to 10000\n"
          "error 14:14 'release_ms' must be a number from 0 to 10000\n");
    CHECK(problems("[[ducking]]\nwhen = 'a'\ntarget = 'b'\namount_db = 1\nhold_ms = 5\n") ==
          "ok\nwarning 7:1 unknown key 'hold_ms'\n");
}

TEST_CASE("mix reader gives an error for a ducking rule whose buses contain each other") {
    constexpr std::string_view buses = "[bus.sfx]\n[bus.steps]\nparent = 'sfx'\n"
                                       "[bus.stone]\nparent = 'steps'\n";
    const auto problems = [&](std::string_view when, std::string_view target) {
        return problems_of(std::string(buses) + "[[ducking]]\nwhen = '" + std::string(when) +
                           "'\ntarget = '" + std::string(target) + "'\namount_db = 6\n");
    };
    CHECK(problems("sfx", "sfx") ==
          "invalid\nerror 6:1 a ducking rule cannot make its own sounds quieter: 'when' and "
          "'target' are the same bus\n");
    CHECK(problems("stone", "sfx") ==
          "invalid\nerror 6:1 a ducking rule cannot make its own sounds quieter: the bus 'stone' "
          "is below the bus 'sfx'\n");
    CHECK(problems("sfx", "stone") ==
          "invalid\nerror 6:1 a ducking rule cannot make its own sounds quieter: the bus 'stone' "
          "is below the bus 'sfx'\n");
    CHECK(problems("steps", "master") ==
          "invalid\nerror 6:1 a ducking rule cannot make its own sounds quieter: the bus 'steps' "
          "is below the bus 'master'\n");
}

TEST_CASE("mix reader accepts 64 ducking rules and gives an error for 65") {
    std::string text = "[bus.a]\n[bus.b]\n";
    for (int index = 0; index < 64; ++index) {
        text += "[[ducking]]\nwhen = 'a'\ntarget = 'b'\namount_db = 1\n";
    }
    CHECK(read(text).status == "ok");
    CHECK(problems_of(text + "[[ducking]]\n") ==
          "invalid\nerror 259:1 a mix can have at most 64 ducking rules\n");
}

TEST_CASE("mix reader reports all problems of a file at once") {
    CHECK(problems_of("[bus.a]\nparent = 'nope'\nvolume_db = 99\n[bus.b.limiter]\n") ==
          "invalid\n"
          "error 3:13 'volume_db' must be a number from -96 to 24\n"
          "error 4:1 only the master bus can have a limiter\n"
          "error 2:10 unknown parent bus 'nope'\n");
}

TEST_CASE("mix reader gives out of memory when the list of buses cannot grow") {
    bool reached_ok = false;
    std::size_t out_of_memory = 0;
    for (std::size_t allowed = 0; allowed < 100 && !reached_ok; ++allowed) {
        CountingAllocator allocator;
        // The parse needs some memory first: it fails as a TOML error, then
        // the reader fails.
        allocator.fail_after(allowed);
        const ReadResult result = read(chain(12), 48000.0, &allocator);
        reached_ok = result.status == "ok";
        if (result.status == "out of memory") {
            ++out_of_memory;
        }
        CHECK(reached_ok || result.status == "toml error" || result.status == "out of memory");
        CHECK(allocator.live_allocations() == 0);
    }
    CHECK(reached_ok);
    CHECK(out_of_memory > 0);
}
