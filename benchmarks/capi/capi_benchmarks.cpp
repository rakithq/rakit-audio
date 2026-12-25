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
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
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

// Files from memory: an event file, a mix file, a tone and a Vorbis file.
struct MemoryFiles {
    std::string events;
    std::string mix;
    std::string tone;
    std::string machine;

    static rkau_result load(void* user_data, const char* path, std::size_t path_length,
                            const void** out_data, std::size_t* out_size) noexcept {
        const auto* self = static_cast<MemoryFiles*>(user_data);
        const std::string_view name(path, path_length);
        const std::string* file = nullptr;
        if (name == "events.toml") {
            file = &self->events;
        } else if (name == "mix.toml") {
            file = &self->mix;
        } else if (name == "tone") {
            file = &self->tone;
        } else if (name == "machine.ogg") {
            file = &self->machine;
        }
        if (file == nullptr) {
            return RKAU_ERROR_FILE_READ;
        }
        *out_data = file->data();
        *out_size = file->size();
        return RKAU_OK;
    }
    static void release(void* /*user_data*/, const void* /*data*/, std::size_t /*size*/) noexcept {}
};

// A stereo context at 48 kHz that reads `files`, with no limits set.
// `failed` gets true at a warning or error about a file.
rkau_context_desc make_desc(CountingAllocator& allocator, MemoryFiles& files, bool& failed) {
    rkau_context_desc desc;
    std::memset(&desc, 0, sizeof(desc));
    desc.struct_size = sizeof(desc);
    desc.version = RKAU_VERSION;
    desc.sample_rate = 48000;
    desc.channel_count = 2;
    desc.allocator = {&allocator, &CountingAllocator::allocate, &CountingAllocator::deallocate};
    desc.files = {&files, &MemoryFiles::load, &MemoryFiles::release};
    desc.diagnostics = {&failed, &fail_on_diagnostic};
    return desc;
}

// Puts `instance` at `distance` from the listener, at `angle` from its
// forward direction.
rkau_result place(rkau_context* context, rkau_instance instance, double angle, double distance) {
    rkau_instance_position position;
    std::memset(&position, 0, sizeof(position));
    position.struct_size = sizeof(position);
    position.position = {static_cast<float>(distance * std::sin(angle)), 0.0F,
                         static_cast<float>(-distance * std::cos(angle))};
    return rkau_instance_set_position(context, instance, &position);
}

// The buses of the bus benchmark, one for each event: two under a parent
// with filters, all with a volume, and the limiter on the master bus.
constexpr std::string_view bus_mix = "[bus.sfx]\nhigh_pass_hz = 80\n"
                                     "[bus.b0]\nparent = 'sfx'\nlow_pass_hz = 4000\n"
                                     "[bus.b1]\nparent = 'sfx'\nvolume_db = -3\n"
                                     "[bus.b2]\nlow_pass_hz = 8000\nhigh_pass_hz = 200\n"
                                     "[bus.b3]\nvolume_db = -6\n"
                                     "[bus.master.limiter]\n";

// 100 samples of 20 render blocks of 512 stereo frames at 48 kHz, with 64
// voices of the sound file `sound` that play the whole time, with the event
// settings `settings`. With a mix file, the voices play on
// its buses b0 to b3 in turns. With `placed`, the voices are on a circle
// around the listener, at distances from 1 to 8. Before each sample,
// untimed, the voices stop and 64 new ones start.
Result render_voices(std::string_view name, std::string sound, std::string_view settings,
                     std::string_view mix = {}, bool placed = false) {
    constexpr int samples = 100;
    constexpr int blocks = 20;
    constexpr std::uint32_t block_frames = 512;
    constexpr int voices = 64;
    CountingAllocator allocator;
    MemoryFiles files;
    // One event for each bus of the mix, or one event on the master bus.
    const int event_count = mix.empty() ? 1 : 4;
    for (int index = 0; index < event_count; ++index) {
        const std::string number = std::to_string(index);
        files.events += "[events.tone" + number + "]\nsounds = ['tone']\n";
        if (!mix.empty()) {
            files.events += "bus = 'b" + number + "'\n";
        }
        files.events += settings;
    }
    files.mix = mix;
    files.tone = std::move(sound);
    bool got_diagnostic = false;
    rkau_context_desc desc = make_desc(allocator, files, got_diagnostic);
    desc.max_voices = voices;
    desc.max_instances = voices;
    desc.max_decoders = voices;
    rkau_context* context = nullptr;
    std::array<rkau_event_id, 4> events{};
    Result result;
    bool loaded = rkau_context_create(&desc, &context) == RKAU_OK &&
                  (mix.empty() || rkau_mix_load(context, "mix.toml", 8) == RKAU_OK) &&
                  rkau_event_file_load(context, "events.toml", 11) == RKAU_OK;
    for (int index = 0; loaded && index < event_count; ++index) {
        const std::string event = "tone" + std::to_string(index);
        loaded = rkau_event_find(context, event.data(), event.size(),
                                 &events.at(static_cast<std::size_t>(index))) == RKAU_OK;
    }
    if (!loaded || got_diagnostic) {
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
        for (std::size_t index = 0; index < instances.size(); ++index) {
            const rkau_event_id event = events.at(index % static_cast<std::size_t>(event_count));
            if (rkau_event_play(context, event, &instances.at(index)) != RKAU_OK) {
                result.failed = true;
            }
            if (placed) {
                const double angle = static_cast<double>(index) * 2.0 * std::numbers::pi / voices;
                if (place(context, instances.at(index), angle,
                          1.0 + static_cast<double>(index % 8)) != RKAU_OK) {
                    result.failed = true;
                }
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

// The same with a 16-bit mono WAV file at `file_rate`.
Result render_voices(std::string_view name, std::uint32_t file_rate, std::string_view settings,
                     std::string_view mix = {}, bool placed = false) {
    return render_voices(
        name,
        rakit::test::make_wav(rakit::test::WavSpec{.sample_rate = file_rate},
                              rakit::test::sine(file_rate, 1, 440.0, 0.25, file_rate)),
        settings, mix, placed);
}

// The bytes of a file of the tests.
std::string read_file(const char* path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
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

// The voices of render_64_voices on four buses of a mix: filters, volumes
// and the limiter of the master bus.
Result render_64_voices_buses() {
    return render_voices("render_64_voices_buses", 48000, "", bus_mix);
}

// The mix of render_64_voices_buses, where each bus also sends to a bus with
// a reverb.
Result render_64_voices_reverb() {
    std::string mix(bus_mix);
    for (int bus = 0; bus < 4; ++bus) {
        mix += "[bus.b" + std::to_string(bus) + ".sends]\nhall = -12\n";
    }
    mix += "[bus.hall.reverb]\n";
    return render_voices("render_64_voices_reverb", 48000, "", mix);
}

// The voices of render_64_voices with a voice low-pass filter from a
// curve, and the pitch of render_64_voices_pitched: each voice goes through
// the resampler and its own filter.
Result render_64_voices_filtered() {
    return render_voices("render_64_voices_filtered", 44100,
                         "pitch_semitones = [-3, 3]\n"
                         "params.depth = { range = [0, 1], default = 0.5 }\n"
                         "curves = [{ param = 'depth', target = 'low_pass_hz', "
                         "points = [[0, 500], [1, 8000]] }]\n");
}

// The voices of render_64_voices_pitched as 3D events on a circle around
// the listener: each voice mixes to mono and pans to the output.
Result render_64_voices_3d() {
    return render_voices("render_64_voices_3d", 44100, "pitch_semitones = [-3, 3]\nspatial = {}\n",
                         {}, true);
}

// Stereo music in an MP3 file of 128 kbit/s, which each voice decodes.
Result render_64_voices_mp3() {
    return render_voices("render_64_voices_mp3", read_file(RAKIT_BENCH_MP3), "");
}

// The scene of the milestone target: 128 real voices of a looped 44.1 kHz
// Vorbis file as 3D events, each with its own low-pass filter, and 1,024
// virtual ones farther away.
class FullScene {
  public:
    static constexpr int real_count = 128;
    static constexpr int virtual_count = 1024;

    FullScene() {
        files_.events = "[events.machine]\nsounds = ['machine.ogg']\nloop = true\nspatial = {}\n"
                        "params.depth = { range = [0, 1], default = 0.5 }\n"
                        "curves = [{ param = 'depth', target = 'low_pass_hz', "
                        "points = [[0, 500], [1, 8000]] }]\n";
        files_.machine = read_file(RAKIT_BENCH_SOUND);
        rkau_context_desc desc = make_desc(allocator_, files_, failed_);
        desc.max_voices = real_count;
        desc.max_decoders = real_count;
        desc.max_instances = real_count + virtual_count;
        desc.max_commands = 2 * (real_count + virtual_count);
        failed_ = rkau_context_create(&desc, &context_) != RKAU_OK ||
                  rkau_event_file_load(context_, "events.toml", 11) != RKAU_OK || failed_;
        rkau_event_id event = 0;
        failed_ = failed_ || rkau_event_find(context_, "machine", 7, &event) != RKAU_OK;
        std::vector<float> output(std::size_t{block_frames} * 2);
        for (int index = 0; index < real_count + virtual_count && !failed_; ++index) {
            rkau_instance instance = 0;
            failed_ = rkau_event_play(context_, event, &instance) != RKAU_OK;
            instances_.push_back(instance);
            // The sounds start at different times, so that they do not all
            // decode a packet in the same block.
            update();
            rkau_context_render(context_, output.data(), 97);
        }
        move(0.0);
        for (int block = 0; block < 100; ++block) {
            update();
            render(output);
        }
        check_states();
    }
    ~FullScene() { rkau_context_destroy(context_); }
    FullScene(const FullScene&) = delete;
    FullScene& operator=(const FullScene&) = delete;
    FullScene(FullScene&&) = delete;
    FullScene& operator=(FullScene&&) = delete;

    static constexpr std::uint32_t block_frames = 512;

    // Turns all sounds around the listener by `turn`. The real ones stand at
    // distances from 1 to 8, the virtual ones from 20 to 27.
    void move(double turn) {
        for (std::size_t index = 0; index < instances_.size() && !failed_; ++index) {
            const double angle = turn + (static_cast<double>(index) * 2.0 * std::numbers::pi / 128);
            const double nearest = index < real_count ? 1.0 : 20.0;
            failed_ = place(context_, instances_[index], angle,
                            nearest + static_cast<double>(index % 8)) != RKAU_OK;
        }
    }
    void update() { rkau_context_update(context_, static_cast<float>(block_frames) / 48000.0F); }
    void render(std::vector<float>& output) {
        rkau_context_render(context_, output.data(), block_frames);
    }
    // The benchmark means nothing with other counts of real and virtual
    // instances.
    void check_states() {
        int real = 0;
        int is_virtual = 0;
        for (const rkau_instance instance : instances_) {
            rkau_instance_state state = RKAU_INSTANCE_STATE_ENDED;
            rkau_instance_get_state(context_, instance, &state);
            real += state == RKAU_INSTANCE_STATE_PLAYING ? 1 : 0;
            is_virtual += state == RKAU_INSTANCE_STATE_VIRTUAL ? 1 : 0;
        }
        if (real != real_count || is_virtual != virtual_count) {
            std::fprintf(stderr, "the scene has %d real and %d virtual instances\n", real,
                         is_virtual);
            failed_ = true;
        }
    }
    [[nodiscard]] bool failed() const noexcept { return failed_; }
    [[nodiscard]] std::size_t allocations() const noexcept { return allocator_.allocations; }

  private:
    CountingAllocator allocator_;
    MemoryFiles files_;
    bool failed_ = false;
    rkau_context* context_ = nullptr;
    std::vector<rkau_instance> instances_;
};

// 100 samples of 20 render blocks of the full scene.
Result render_128_voices_1024_virtual() {
    FullScene scene;
    Result result;
    std::vector<float> output(std::size_t{FullScene::block_frames} * 2);
    const std::size_t before = scene.allocations();
    for (int sample = 0; sample < 100; ++sample) {
        scene.update();
        const double start = now_ms();
        for (int block = 0; block < 20; ++block) {
            scene.render(output);
        }
        result.times.push_back(now_ms() - start);
    }
    result.allocations = scene.allocations() - before;
    scene.check_states();
    result.failed = scene.failed();
    return result;
}

// 100 samples of 20 render blocks of the full scene, where each sound moves
// before each block: the volumes and the pans of all voices ramp. The moves and
// the updates between the blocks are not in the times.
Result render_moving_scene() {
    FullScene scene;
    Result result;
    std::vector<float> output(std::size_t{FullScene::block_frames} * 2);
    const std::size_t before = scene.allocations();
    double turn = 0.0;
    for (int sample = 0; sample < 100; ++sample) {
        double time = 0.0;
        for (int block = 0; block < 20; ++block) {
            turn += 0.01;
            scene.move(turn);
            scene.update();
            const double start = now_ms();
            scene.render(output);
            time += now_ms() - start;
        }
        result.times.push_back(time);
    }
    result.allocations = scene.allocations() - before;
    scene.check_states();
    result.failed = scene.failed();
    return result;
}

// 100 samples of 20 updates of the full scene, where each sound moves before
// each update: the choice of the real voices and the new pans. The moves and
// the blocks between them are not in the times.
Result update_1152_instances() {
    FullScene scene;
    Result result;
    std::vector<float> output(std::size_t{FullScene::block_frames} * 2);
    const std::size_t before = scene.allocations();
    double turn = 0.0;
    for (int sample = 0; sample < 100; ++sample) {
        double time = 0.0;
        for (int step = 0; step < 20; ++step) {
            turn += 0.01;
            scene.move(turn);
            const double start = now_ms();
            scene.update();
            time += now_ms() - start;
            scene.render(output);
        }
        result.times.push_back(time);
    }
    result.allocations = scene.allocations() - before;
    scene.check_states();
    result.failed = scene.failed();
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
    const std::array<std::pair<std::string_view, Result (*)()>, 11> benchmarks = {{
        {"get_version", get_version},
        {"render_64_voices", render_64_voices},
        {"render_64_voices_pitched", render_64_voices_pitched},
        {"render_64_voices_buses", render_64_voices_buses},
        {"render_64_voices_reverb", render_64_voices_reverb},
        {"render_64_voices_filtered", render_64_voices_filtered},
        {"render_64_voices_3d", render_64_voices_3d},
        {"render_64_voices_mp3", render_64_voices_mp3},
        {"render_128_voices_1024_virtual", render_128_voices_1024_virtual},
        {"render_moving_scene", render_moving_scene},
        {"update_1152_instances", update_1152_instances},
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
