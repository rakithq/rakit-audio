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
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>
#include <numbers>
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

void append_u16(std::string& bytes, std::uint32_t value) {
    bytes += static_cast<char>(value & 0xFFU);
    bytes += static_cast<char>((value >> 8U) & 0xFFU);
}

void append_u32(std::string& bytes, std::uint32_t value) {
    append_u16(bytes, value & 0xFFFFU);
    append_u16(bytes, value >> 16U);
}

// A 16-bit mono WAV file of a 440 Hz tone at 48,000 frames per second.
std::string tone_wav(std::uint32_t frames) {
    std::string data;
    for (std::uint32_t frame = 0; frame < frames; ++frame) {
        const double value = 0.25 * std::sin(2.0 * std::numbers::pi * 440.0 * frame / 48000.0);
        append_u16(data, static_cast<std::uint32_t>(static_cast<std::int32_t>(value * 32767.0)));
    }
    std::string bytes = "RIFF";
    append_u32(bytes, static_cast<std::uint32_t>(36 + data.size()));
    bytes += "WAVEfmt ";
    append_u32(bytes, 16);
    append_u16(bytes, 1);
    append_u16(bytes, 1);
    append_u32(bytes, 48000);
    append_u32(bytes, 96000);
    append_u16(bytes, 2);
    append_u16(bytes, 16);
    bytes += "data";
    append_u32(bytes, static_cast<std::uint32_t>(data.size()));
    return bytes + data;
}

// 100 samples of 20 render blocks of 512 stereo frames at 48 kHz, with 64
// voices of a 16-bit mono WAV file that play the whole time. Before each
// sample, untimed, the voices stop and 64 new ones start.
Result render_64_voices() {
    constexpr int samples = 100;
    constexpr int blocks = 20;
    constexpr std::uint32_t block_frames = 512;
    constexpr int voices = 64;
    CountingAllocator allocator;
    MemoryFiles files;
    files.tone = tone_wav(48000);
    rkau_context_desc desc;
    std::memset(&desc, 0, sizeof(desc));
    desc.struct_size = sizeof(desc);
    desc.version = RKAU_VERSION;
    desc.sample_rate = 48000;
    desc.channel_count = 2;
    desc.allocator = {&allocator, &CountingAllocator::allocate, &CountingAllocator::deallocate};
    desc.files = {&files, &MemoryFiles::load, &MemoryFiles::release};
    desc.max_voices = voices;
    desc.max_instances = voices;
    rkau_context* context = nullptr;
    rkau_event_id event = 0;
    Result result;
    if (rkau_context_create(&desc, &context) != RKAU_OK ||
        rkau_event_file_load(context, "events.toml", 11) != RKAU_OK ||
        rkau_event_find(context, "tone", 4, &event) != RKAU_OK) {
        std::fputs("render_64_voices: the context did not start\n", stderr);
        rkau_context_destroy(context);
        result.times.push_back(0.0);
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
            rkau_event_play(context, event, &instance);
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

} // namespace

int main(int argc, char** argv) {
    std::string_view filter;
    if (argc == 3 && std::strcmp(argv[1], "--filter") == 0) {
        filter = argv[2];
    } else if (argc != 1) {
        std::fprintf(stderr, "usage: %s [--filter TEXT]\n", argv[0]);
        return 2;
    }
    const std::array<std::pair<std::string_view, Result (*)()>, 2> benchmarks = {{
        {"get_version", get_version},
        {"render_64_voices", render_64_voices},
    }};
    for (const auto& [name, run] : benchmarks) {
        if (name.find(filter) != std::string_view::npos) {
            print(name, run());
        }
    }
    return 0;
}
