// Benchmarks of the C API. Each benchmark prints one JSON line: the times of
// its samples and the allocations of the library in all timed samples
// (docs/benchmarks.md). scripts/compare-benchmarks.py reads these lines.
//
//     rakit_audio_benchmarks [--filter TEXT]

#include "bench_commit.hpp"

#include <rakit_audio.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <utility>
#include <vector>

namespace {

double now_ms() noexcept {
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double, std::milli>(clock::now().time_since_epoch()).count();
}

struct Result {
    std::vector<double> times;
    std::size_t allocations = 0;
};

void print(std::string_view name, Result result) {
    std::ranges::sort(result.times);
    const auto at = [&result](double fraction) {
        return result.times[static_cast<std::size_t>(fraction *
                                                     static_cast<double>(result.times.size() - 1))];
    };
    std::printf("{\"benchmark\":\"%.*s\",\"samples\":%zu,\"median_ms\":%.4f,\"p99_ms\":%.4f,"
                "\"min_ms\":%.4f,\"allocations\":%zu,\"commit\":\"%s\"}\n",
                static_cast<int>(name.size()), name.data(), result.times.size(), at(0.5), at(0.99),
                result.times.front(), result.allocations, RAKIT_BENCH_COMMIT);
    std::fflush(stdout);
}

// An example: 100 samples of 10,000,000 calls of rkau_get_version. A sample
// takes some milliseconds, so that noise of the machine does not change the
// median much. The library has no allocator yet, so the allocations are 0.
// Replace it with the benchmarks of the performance targets of the library.
Result get_version() {
    constexpr int samples = 100;
    constexpr int calls = 10000000;
    Result result;
    std::uint32_t sum = 0;
    for (int sample = 0; sample < samples; ++sample) {
        const double start = now_ms();
        for (int call = 0; call < calls; ++call) {
            sum += rkau_get_version();
        }
        result.times.push_back(now_ms() - start);
    }
    // Uses the result, so that the compiler keeps the calls.
    if (sum == 0) {
        std::fputs("rkau_get_version gave 0\n", stderr);
    }
    return result;
}

} // namespace

int main(int argc, char** argv) {
    std::string_view filter;
    if (argc == 3 && std::strcmp(argv[1], "--filter") == 0) {
        filter = argv[2];
    } else if (argc != 1) {
        std::fprintf(stderr, "usage: %s [--filter TEXT]\n", argv[0]);
        return 2;
    }
    const std::array<std::pair<std::string_view, Result (*)()>, 1> benchmarks = {{
        {"get_version", get_version},
    }};
    for (const auto& [name, run] : benchmarks) {
        if (name.find(filter) != std::string_view::npos) {
            print(name, run());
        }
    }
    return 0;
}
