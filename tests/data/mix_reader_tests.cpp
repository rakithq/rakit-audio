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
using rakit::audio::data::MixDefinition;
using rakit::audio::data::read_mix_file;
using rakit::audio::data::TomlDocument;
using rakit::test::CountingAllocator;

namespace {

constexpr rkau_memory_tag test_tag = 4;

// The result of a read: one line for each bus, "NAME@LINE:COLUMN
// parent=NAME volume=DB low=HZ high=HZ"; one line for the limiter,
// "limiter=CEILING/RELEASE" or "limiter=none"; the diagnostics as
// "warning|error LINE:COLUMN MESSAGE" lines; and "ok" or "invalid".
struct ReadResult {
    std::string buses;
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
        return {.buses = {}, .limiter = {}, .diagnostics = {}, .status = "toml error"};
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
