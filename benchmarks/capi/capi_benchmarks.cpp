// Benchmarks of the C API. Each benchmark prints one JSON line: the times of
// its samples and the allocations of the library in all timed samples
// (docs/benchmarks.md). scripts/compare-benchmarks.py reads these lines.
//
//     rakit_audio_benchmarks [--filter TEXT]

#include "bench_commit.hpp"
#include "wav_bytes.hpp"

#include <rakit_audio.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>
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
    // The benchmark could not measure what it says, so its numbers mean
    // nothing.
    bool failed = false;
};

// Sorts the times of `result` in place.
void print(std::string_view name, Result& result) {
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

// 100 samples of 10,000,000 calls of rkau_get_version: the cost of one call
// into the library.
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

// Any warning or error about the files makes the benchmark fail: an event
// with a missing sound still plays, but it renders silence.
void fail_on_diagnostic(void* user_data, const rkau_diagnostic* diagnostic) noexcept {
    *static_cast<bool*>(user_data) = true;
    std::fprintf(stderr, "render benchmark: %.*s\n", static_cast<int>(diagnostic->message_length),
                 diagnostic->message);
}

// A host allocator that counts allocations.
struct CountingAllocator {
    std::size_t allocations = 0;

    static void* allocate(void* user_data, std::size_t size, std::size_t alignment,
                          rkau_memory_tag /*tag*/) noexcept {
        ++static_cast<CountingAllocator*>(user_data)->allocations;
        return ::operator new(size, std::align_val_t{alignment}, std::nothrow);
    }
    static void deallocate(void* /*user_data*/, void* memory, std::size_t /*size*/,
                           std::size_t alignment, rkau_memory_tag /*tag*/) noexcept {
        ::operator delete(memory, std::align_val_t{alignment});
    }
};

// Files from memory: an event file and a WAV file.
struct MemoryFiles {
    std::string events = "[events.tone]\nsounds = ['tone.wav']\n";
    std::string tone;

    static rkau_result load(void* user_data, const char* path, std::size_t path_length,
                            const void** out_data, std::size_t* out_size) noexcept {
        const auto* self = static_cast<MemoryFiles*>(user_data);
        const std::string_view name(path, path_length);
        const std::string* file = name == "events.toml" ? &self->events
                                  : name == "tone.wav"  ? &self->tone
                                                        : nullptr;
        if (file == nullptr) {
            return RKAU_ERROR_FILE_READ;
        }
        *out_data = file->data();
        *out_size = file->size();
        return RKAU_OK;
    }
    static void release(void* /*user_data*/, const void* /*data*/, std::size_t /*size*/) noexcept {}
};

// 100 samples of 20 render blocks of 512 stereo frames at 48 kHz, with 64
// voices of a 16-bit mono WAV file at `file_rate` that play the whole time,
// with the event settings `settings`. Before each sample, untimed, the
// voices stop and 64 new ones start.
Result render_voices(std::string_view name, std::uint32_t file_rate, std::string_view settings) {
    constexpr int samples = 100;
    constexpr int blocks = 20;
    constexpr std::uint32_t block_frames = 512;
    constexpr int voices = 64;
    CountingAllocator allocator;
    MemoryFiles files;
    files.events += settings;
    files.tone = rakit::test::make_wav(rakit::test::WavSpec{.sample_rate = file_rate},
                                       rakit::test::sine(file_rate, 1, 440.0, 0.25, file_rate));
    rkau_context_desc desc;
    std::memset(&desc, 0, sizeof(desc));
    desc.struct_size = sizeof(desc);
    desc.version = RKAU_VERSION;
    desc.sample_rate = 48000;
    desc.channel_count = 2;
    desc.allocator = {&allocator, &CountingAllocator::allocate, &CountingAllocator::deallocate};
    desc.files = {&files, &MemoryFiles::load, &MemoryFiles::release};
    bool got_diagnostic = false;
    desc.diagnostics = {&got_diagnostic, &fail_on_diagnostic};
    desc.max_voices = voices;
    desc.max_instances = voices;
    rkau_context* context = nullptr;
    rkau_event_id event = 0;
    Result result;
    if (rkau_context_create(&desc, &context) != RKAU_OK ||
        rkau_event_file_load(context, "events.toml", 11) != RKAU_OK ||
        rkau_event_find(context, "tone", 4, &event) != RKAU_OK || got_diagnostic) {
        std::fprintf(stderr, "%.*s: the context or its event file did not load\n",
                     static_cast<int>(name.size()), name.data());
        rkau_context_destroy(context);
        result.times.push_back(0.0);
        result.failed = true;
        return result;
    }
    std::vector<float> output(std::size_t{block_frames} * 2);
    std::array<rkau_instance, voices> instances{};
    for (int sample = 0; sample < samples; ++sample) {
        for (const rkau_instance instance : instances) {
            rkau_instance_stop(context, instance, 0.0F);
        }
        rkau_context_update(context, 0.0F);
        rkau_context_render(context, output.data(), 1);
        rkau_context_update(context, 0.0F);
        for (rkau_instance& instance : instances) {
            if (rkau_event_play(context, event, &instance) != RKAU_OK) {
                result.failed = true;
            }
        }
        rkau_context_update(context, 0.0F);
        const std::size_t before = allocator.allocations;
        const double start = now_ms();
        for (int block = 0; block < blocks; ++block) {
            rkau_context_render(context, output.data(), block_frames);
        }
        result.times.push_back(now_ms() - start);
        result.allocations += allocator.allocations - before;
    }
    rkau_context_destroy(context);
    return result;
}

// Sounds at the output rate with no pitch: each frame of the output is a
// frame of the sound.
Result render_64_voices() {
    return render_voices("render_64_voices", 48000, "");
}

// Sounds at 44.1 kHz with a random pitch: each frame of the output goes
// through the resampler.
Result render_64_voices_pitched() {
    return render_voices("render_64_voices_pitched", 44100, "pitch_semitones = [-3, 3]\n");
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
    const std::array<std::pair<std::string_view, Result (*)()>, 3> benchmarks = {{
        {"get_version", get_version},
        {"render_64_voices", render_64_voices},
        {"render_64_voices_pitched", render_64_voices_pitched},
    }};
    int status = 0;
    for (const auto& [name, run] : benchmarks) {
        if (name.find(filter) != std::string_view::npos) {
            Result result = run();
            print(name, result);
            if (result.failed) {
                std::fprintf(stderr, "%.*s: the benchmark failed\n", static_cast<int>(name.size()),
                             name.data());
                status = 1;
            }
        }
    }
    return status;
}
