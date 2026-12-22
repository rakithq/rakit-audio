// Tests of the mix with voices that decode while they play: compressed
// Vorbis files and streams (WAV and Vorbis) on buses, with the bus pause,
// the bus volume and the limiter.
#include "golden_audio.hpp"
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_test.hpp"
#include "test_host.hpp"
#include "wav_bytes.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::max_difference;
using rakit::test::MemoryStreams;
using rakit::test::peak;
using rakit::test::TestHost;
using rakit::test::WavEncoding;
using rakit::test::WavSpec;

namespace {

// The bus ramps: 5 ms at 48 kHz.
constexpr std::size_t ramp_frames = 240;

// The value of frame `frame` of ramp.wav: it tells the play position.
float ramp_at(std::size_t frame) {
    return static_cast<float>(static_cast<double>(frame + 1) * 1e-5);
}

// A float mono WAV file of 48,000 frames whose frame i has the value
// (i + 1) / 100000.
std::string ramp_wav() {
    std::vector<double> samples(48000);
    for (std::size_t frame = 0; frame < samples.size(); ++frame) {
        samples[frame] = static_cast<double>(ramp_at(frame));
    }
    return rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32}, samples);
}

std::uint64_t underruns(const rkau_context* context) {
    rkau_debug_counters counters{};
    counters.struct_size = sizeof(counters);
    CHECK(rkau_debug_get_counters(context, &counters) == RKAU_OK);
    return counters.stream_underruns;
}

// The mix of the tests: "game" with the child "steps", and "menu".
constexpr std::string_view mix_file = "[bus.game]\n"
                                      "volume_db = -6\n"
                                      "[bus.steps]\n"
                                      "parent = 'game'\n"
                                      "volume_db = -6\n"
                                      "[bus.menu]\n";

// The events of the tests. Each sound has an event in each load mode on the
// "steps" bus: "ramp_*" (a float WAV file that tells its play position) and
// "sweep_*" (a Vorbis file), and "sweep_master" with no bus.
constexpr std::string_view events_file = "[events.ramp_decoded]\n"
                                         "sounds = ['ramp.wav']\nload = 'decoded'\nbus = 'steps'\n"
                                         "[events.ramp_stream]\n"
                                         "sounds = ['ramp.wav']\nload = 'stream'\nbus = 'steps'\n"
                                         "[events.sweep_decoded]\n"
                                         "sounds = ['sweep.ogg']\nload = 'decoded'\nbus = 'steps'\n"
                                         "[events.sweep_compressed]\n"
                                         "sounds = ['sweep.ogg']\nbus = 'steps'\n"
                                         "[events.sweep_stream]\n"
                                         "sounds = ['sweep.ogg']\nload = 'stream'\nbus = 'steps'\n"
                                         "[events.sweep_master]\n"
                                         "sounds = ['sweep.ogg']\n"
                                         "[events.chord]\n"
                                         "sounds = ['chord.ogg']\nload = 'stream'\n";

// A context with the mix and the events of the tests, files and streams
// from memory. The streams use the smallest blocks, so that a few frames
// fill a block.
class SourceContext {
  public:
    explicit SourceContext(bool load_mix = true) {
        const std::string ramp = ramp_wav();
        const std::string sweep = rakit::test::golden_bytes("input_vorbis_sweep_mono.ogg");
        const std::string chord = rakit::test::golden_bytes("input_vorbis_chord_stereo.ogg");
        host.files.add("mix.toml", std::string(mix_file));
        host.files.add("events.toml", std::string(events_file));
        const auto add = [this](const std::string& name, const std::string& bytes) {
            host.files.add(name, bytes);
            host.streams.add(name, bytes);
        };
        add("ramp.wav", ramp);
        add("sweep.ogg", sweep);
        add("chord.ogg", chord);
        rkau_context_desc desc = host.context_desc();
        desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
        desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
        ready = rkau_context_create(&desc, &context) == RKAU_OK &&
                (!load_mix || rkau_mix_load(context, "mix.toml", 8) == RKAU_OK) &&
                rkau_event_file_load(context, "events.toml", 11) == RKAU_OK;
    }
    ~SourceContext() {
        // A pending read keeps the context: complete it, then destroy.
        host.streams.set_mode(MemoryStreams::Mode::synchronous);
        host.streams.complete_reads();
        rkau_context_destroy(context);
    }
    SourceContext(const SourceContext&) = delete;
    SourceContext& operator=(const SourceContext&) = delete;
    SourceContext(SourceContext&&) = delete;
    SourceContext& operator=(SourceContext&&) = delete;

    [[nodiscard]] bool ok() const noexcept { return ready; }

    [[nodiscard]] rkau_instance play(std::string_view name) const {
        rkau_event_id event = 0;
        rkau_instance instance = 0;
        if (rkau_event_find(context, name.data(), name.size(), &event) == RKAU_OK) {
            rkau_event_play(context, event, &instance);
        }
        return instance;
    }

    [[nodiscard]] rkau_result pause(std::string_view bus_name, std::uint32_t paused) const {
        rkau_bus_id bus = 0;
        rkau_bus_find(context, bus_name.data(), bus_name.size(), &bus);
        return rkau_bus_set_paused(context, bus, paused);
    }

    void update() const { rkau_context_update(context, 0.0F); }

    // Renders `frames` frames and gives the left channel.
    [[nodiscard]] std::vector<float> render_left(std::size_t frames) const {
        std::vector<float> all(frames * 2, 99.0F);
        rkau_context_render(context, all.data(), static_cast<std::uint32_t>(frames));
        std::vector<float> left;
        left.reserve(frames);
        for (std::size_t sample = 0; sample < all.size(); sample += 2) {
            left.push_back(all[sample]);
        }
        return left;
    }

    // Renders `frames` frames in blocks of 256, with an update before each
    // block, and gives the left channel.
    [[nodiscard]] std::vector<float> run(std::size_t frames) const {
        std::vector<float> left;
        for (std::size_t done = 0; done < frames; done += 256) {
            update();
            const std::vector<float> block = render_left(std::min<std::size_t>(256, frames - done));
            left.insert(left.end(), block.begin(), block.end());
        }
        return left;
    }

    [[nodiscard]] rkau_instance_state state(rkau_instance instance) const {
        rkau_instance_state state = RKAU_INSTANCE_STATE_PLAYING;
        rkau_instance_get_state(context, instance, &state);
        return state;
    }

    TestHost host;
    rkau_context* context = nullptr;
    // The context, its mix and its events loaded.
    bool ready = false;
};

// The left channel of `event` from its start, `frames` frames, in a fresh
// context with the mix or with no mix.
std::vector<float> render_event(std::string_view event, std::size_t frames, bool load_mix) {
    const SourceContext context(load_mix);
    if (!context.ok() || context.play(event) == 0) {
        return {};
    }
    std::vector<float> left = context.run(frames + 2048);
    // A stream starts when its first blocks are read: from its first sound.
    const auto first = std::ranges::find_if(left, [](float sample) { return sample != 0.0F; });
    left.erase(left.begin(), first);
    left.resize(frames);
    return left;
}

// What a pause test pauses: the bus of the sound, or its instance.
enum class PauseOf : std::uint8_t { bus, instance };

// The sound of the pause test: `event` plays 1000 frames, its bus or its
// instance pauses for 2000 frames, then it resumes for 1000 frames, in blocks
// of 256 frames with an update before each. The first block where it sounds
// is frame 0.
struct PauseRun {
    std::vector<float> before;
    std::vector<float> paused;
    std::vector<float> resumed;
    std::uint64_t underruns = 0;
};

PauseRun pause_run(std::string_view event, PauseOf target = PauseOf::bus) {
    PauseRun result;
    const SourceContext context;
    const rkau_instance instance = context.ok() ? context.play(event) : 0;
    if (instance == 0) {
        return result;
    }
    const auto set_paused = [&](std::uint32_t paused) {
        static_cast<void>(target == PauseOf::bus
                              ? context.pause("steps", paused)
                              : rkau_instance_set_paused(context.context, instance, paused));
    };
    // Wait for the first sound, so that the stream and the decoded sound
    // line up.
    for (int step = 0; step < 16; ++step) {
        context.update();
        const float first = context.render_left(1).front();
        if (first != 0.0F) {
            result.before.push_back(first);
            for (const float sample : context.run(999)) {
                result.before.push_back(sample);
            }
            break;
        }
    }
    set_paused(1);
    result.paused = context.run(2000);
    set_paused(0);
    result.resumed = context.run(1000);
    result.underruns = underruns(context.context);
    return result;
}

// The volume of the bus "steps" with its parent "game": -12 dB.
constexpr float steps_gain = 0.2511886432F;

} // namespace

TEST_CASE("mix source voices of compressed and streamed sounds route to their bus") {
    const std::vector<float> master = render_event("sweep_master", 48000, false);
    REQUIRE(peak(master) > 0.3F);
    std::vector<float> scaled = master;
    for (float& sample : scaled) {
        sample *= steps_gain;
    }
    for (const std::string_view event : {"sweep_decoded", "sweep_compressed", "sweep_stream"}) {
        const std::vector<float> on_bus = render_event(event, 48000, true);
        CHECK(max_difference(on_bus, scaled) <= 1e-5F);
    }
    // A WAV stream: each frame is the value of the file at -12 dB.
    const std::vector<float> stream = render_event("ramp_stream", 4800, true);
    std::vector<float> expected(4800);
    for (std::size_t frame = 0; frame < expected.size(); ++frame) {
        expected[frame] = ramp_at(frame) * steps_gain;
    }
    CHECK(max_difference(stream, expected) <= 1e-7F);
}

TEST_CASE("mix source pause of a stream and of a compressed sound resumes at the same position") {
    // The decoded sound is the reference: its pause is exact (mix tests).
    const PauseRun decoded = pause_run("ramp_decoded");
    const PauseRun stream = pause_run("ramp_stream");
    REQUIRE(decoded.before.size() == 1000);
    CHECK(stream.before == decoded.before);
    CHECK(stream.paused == decoded.paused);
    CHECK(stream.resumed == decoded.resumed);
    CHECK(stream.underruns == 0);
    // The resume plays on from frame 1240 of the sound (after a ramp out
    // of 240 frames), at -12 dB, with the ramp in.
    CHECK(std::abs(stream.resumed[ramp_frames] - (ramp_at(1240 + ramp_frames) * steps_gain)) <
          1e-8F);
    const PauseRun sweep_decoded = pause_run("sweep_decoded");
    const PauseRun sweep_compressed = pause_run("sweep_compressed");
    const PauseRun sweep_stream = pause_run("sweep_stream");
    REQUIRE(peak(sweep_decoded.before) > 0.0F);
    CHECK(std::ranges::all_of(
        std::vector<float>(sweep_decoded.paused.begin() + ramp_frames, sweep_decoded.paused.end()),
        [](float sample) { return sample == 0.0F; }));
    for (const PauseRun* run : {&sweep_compressed, &sweep_stream}) {
        CHECK(max_difference(run->before, sweep_decoded.before) <= 1e-5F);
        CHECK(max_difference(run->paused, sweep_decoded.paused) <= 1e-5F);
        CHECK(max_difference(run->resumed, sweep_decoded.resumed) <= 1e-5F);
        CHECK(run->underruns == 0);
    }
}

TEST_CASE("mix source pause of an instance gives the same samples as a pause of its bus") {
    for (const std::string_view event :
         {"ramp_decoded", "ramp_stream", "sweep_decoded", "sweep_compressed", "sweep_stream"}) {
        const PauseRun bus = pause_run(event);
        const PauseRun instance = pause_run(event, PauseOf::instance);
        REQUIRE(peak(bus.before) > 0.0F);
        CHECK(instance.before == bus.before);
        CHECK(instance.paused == bus.paused);
        CHECK(instance.resumed == bus.resumed);
        CHECK(instance.underruns == 0);
    }
}

TEST_CASE("mix source stream on a paused bus waits at its first frame, with no underrun") {
    const SourceContext context;
    REQUIRE(context.ok());
    REQUIRE(context.pause("game", 1) == RKAU_OK);
    context.update();
    const rkau_instance stream = context.play("ramp_stream");
    REQUIRE(stream != 0);
    const std::vector<float> paused = context.run(48000);
    CHECK(peak(paused) == 0.0F);
    CHECK(context.state(stream) == RKAU_INSTANCE_STATE_PLAYING);
    // The ring is full: the host got no more reads than the ring holds.
    const std::size_t reads = context.host.streams.total_reads();
    CHECK(reads <= RKAU_MIN_STREAM_BLOCKS_AHEAD + 2);
    CHECK(context.run(4800).size() == 4800);
    CHECK(context.host.streams.total_reads() == reads);
    REQUIRE(context.pause("game", 0) == RKAU_OK);
    const std::vector<float> resumed = context.run(1000);
    CHECK(std::abs(resumed[0] - (ramp_at(0) * steps_gain / static_cast<float>(ramp_frames))) <
          1e-10F);
    CHECK(std::abs(resumed[999] - (ramp_at(999) * steps_gain)) < 1e-8F);
    CHECK(underruns(context.context) == 0);
}

TEST_CASE("mix source paused stream counts no underrun while its reads are late") {
    SourceContext context;
    REQUIRE(context.ok());
    context.host.streams.set_mode(MemoryStreams::Mode::deferred);
    const rkau_instance stream = context.play("ramp_stream");
    REQUIRE(stream != 0);
    // The stream plays while the disk keeps up.
    std::vector<float> played;
    for (int step = 0; step < 8; ++step) {
        context.update();
        context.host.streams.complete_reads();
        const std::vector<float> block = context.render_left(256);
        played.insert(played.end(), block.begin(), block.end());
    }
    REQUIRE(peak(played) > 0.0F);
    // The bus pauses, and the disk completes no read for a long time.
    REQUIRE(context.pause("steps", 1) == RKAU_OK);
    for (int step = 0; step < 400; ++step) {
        context.update();
        static_cast<void>(context.render_left(256));
    }
    CHECK(underruns(context.context) == 0);
    CHECK(context.state(stream) == RKAU_INSTANCE_STATE_PLAYING);
    // The late reads come during the pause; the resume plays on with no
    // underrun and no gap.
    context.host.streams.complete_reads();
    context.update();
    context.host.streams.complete_reads();
    REQUIRE(context.pause("steps", 0) == RKAU_OK);
    std::vector<float> resumed;
    for (int step = 0; step < 8; ++step) {
        context.update();
        context.host.streams.complete_reads();
        const std::vector<float> block = context.render_left(256);
        resumed.insert(resumed.end(), block.begin(), block.end());
    }
    CHECK(underruns(context.context) == 0);
    // The voice played on from the frame after its ramp out.
    const auto first = std::ranges::find_if(played, [](float sample) { return sample != 0.0F; });
    const auto played_frames = static_cast<std::size_t>(played.end() - first) + ramp_frames;
    CHECK(std::abs(resumed[ramp_frames] - (ramp_at(played_frames + ramp_frames) * steps_gain)) <
          1e-8F);
}

TEST_CASE("mix source stop of a paused stream ends it at once and closes the stream") {
    const SourceContext context;
    REQUIRE(context.ok());
    const rkau_instance stream = context.play("sweep_stream");
    REQUIRE(stream != 0);
    static_cast<void>(context.run(2048));
    REQUIRE(context.pause("steps", 1) == RKAU_OK);
    static_cast<void>(context.run(1024));
    REQUIRE(rkau_instance_stop(context.context, stream, 2.0F) == RKAU_OK);
    static_cast<void>(context.run(512));
    CHECK(context.state(stream) == RKAU_INSTANCE_STATE_ENDED);
    context.update();
    CHECK(context.host.streams.open_streams() == 0);
}

TEST_CASE("mix source fade stop of a stream during a pause ramp ends at the ramp end") {
    const SourceContext context;
    REQUIRE(context.ok());
    const rkau_instance stream = context.play("sweep_stream");
    REQUIRE(stream != 0);
    static_cast<void>(context.run(2048));
    REQUIRE(context.pause("steps", 1) == RKAU_OK);
    REQUIRE(rkau_instance_stop(context.context, stream, 2.0F) == RKAU_OK);
    context.update();
    const std::vector<float> ramp = context.render_left(ramp_frames);
    CHECK(peak(std::vector<float>(ramp.begin(), ramp.begin() + 64)) > 0.0F);
    context.update();
    CHECK(context.state(stream) == RKAU_INSTANCE_STATE_ENDED);
}

namespace {

// A context of `host` with `desc`, the mix file mix.toml and the events of
// events.toml, or null when one of them fails.
rkau_context* make_context(const rkau_context_desc& desc) {
    rkau_context* context = nullptr;
    if (rkau_context_create(&desc, &context) != RKAU_OK) {
        return nullptr;
    }
    if (rkau_mix_load(context, "mix.toml", 8) != RKAU_OK ||
        rkau_event_file_load(context, "events.toml", 11) != RKAU_OK) {
        rkau_context_destroy(context);
        return nullptr;
    }
    return context;
}

// Plays the event `name`, and gives the handle or 0.
rkau_instance play_event(rkau_context* context, std::string_view name) {
    rkau_event_id event = 0;
    rkau_instance instance = 0;
    if (rkau_event_find(context, name.data(), name.size(), &event) == RKAU_OK) {
        rkau_event_play(context, event, &instance);
    }
    return instance;
}

} // namespace

TEST_CASE("mix source limiter keeps loud compressed and streamed voices under the ceiling") {
    TestHost host;
    const std::string chord = rakit::test::golden_bytes("input_vorbis_chord_stereo.ogg");
    host.files.add("chord.ogg", chord);
    host.streams.add("chord.ogg", chord);
    host.files.add("mix.toml", "[bus.master.limiter]\nceiling_db = -6\n");
    host.files.add("events.toml", "[events.compressed]\nsounds = ['chord.ogg']\n"
                                  "volume_db = 12\n"
                                  "[events.stream]\nsounds = ['chord.ogg']\nload = 'stream'\n"
                                  "volume_db = 12\n");
    rkau_context* context = make_context(host.context_desc());
    REQUIRE(context != nullptr);
    for (const std::string_view name : {"compressed", "stream", "compressed", "stream"}) {
        REQUIRE(play_event(context, name) != 0);
    }
    std::vector<float> all;
    std::vector<float> block(std::size_t{512} * 2);
    for (int step = 0; step < 100; ++step) {
        rkau_context_update(context, 0.0F);
        rkau_context_render(context, block.data(), 512);
        all.insert(all.end(), block.begin(), block.end());
    }
    const auto ceiling = static_cast<float>(std::pow(10.0, -6.0 / 20.0));
    CHECK(peak(all) <= ceiling);
    CHECK(peak(all) > 0.9F * ceiling);
    rkau_context_destroy(context);
}

namespace {

rkau_instance_state state_of(rkau_context* context, rkau_instance instance) {
    rkau_instance_state state = 99;
    rkau_instance_get_state(context, instance, &state);
    return state;
}

// Updates and renders `count` blocks of 256 frames, and gives the last one.
std::vector<float> run_blocks(rkau_context* context, int count) {
    std::vector<float> block(std::size_t{256} * 2);
    for (int step = 0; step < count; ++step) {
        rkau_context_update(context, 0.0F);
        rkau_context_render(context, block.data(), 256);
    }
    return block;
}

} // namespace

TEST_CASE("mix source stream that waits on a paused bus keeps its voice and plays later") {
    TestHost host;
    const std::string ramp = ramp_wav();
    host.files.add("ramp.wav", ramp);
    host.streams.add("ramp.wav", ramp);
    host.files.add("mix.toml", std::string(mix_file));
    host.files.add("events.toml", "[events.low]\nsounds = ['ramp.wav']\nload = 'stream'\n"
                                  "bus = 'steps'\npriority = 1\n"
                                  "[events.high]\nsounds = ['ramp.wav']\nbus = 'menu'\n"
                                  "priority = 200\n");
    rkau_context_desc desc = host.context_desc();
    desc.max_voices = 1;
    rkau_context* context = make_context(desc);
    REQUIRE(context != nullptr);
    rkau_bus_id steps = 0;
    rkau_bus_find(context, "steps", 5, &steps);
    REQUIRE(rkau_bus_set_paused(context, steps, 1) == RKAU_OK);
    const rkau_instance waiting = play_event(context, "low");
    REQUIRE(waiting != 0);
    const rkau_instance high = play_event(context, "high");
    REQUIRE(high != 0);
    CHECK(peak(run_blocks(context, 4)) == 0.0F);
    CHECK(state_of(context, waiting) == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(state_of(context, high) == RKAU_INSTANCE_STATE_VIRTUAL);
    REQUIRE(rkau_bus_set_paused(context, steps, 0) == RKAU_OK);
    const std::vector<float> block = run_blocks(context, 1);
    // The stream plays from its first frame, after the fade in of the bus.
    // Both buses above it have -6 dB.
    const auto volume = static_cast<float>(std::pow(10.0, -12.0 / 20.0));
    CHECK(std::abs(block[std::size_t{250} * 2] - (volume * ramp_at(250))) < 1e-7F);
    REQUIRE(rkau_instance_stop(context, waiting, 0.0F) == RKAU_OK);
    run_blocks(context, 2);
    CHECK(host.streams.open_streams() == 0);
    CHECK(state_of(context, high) == RKAU_INSTANCE_STATE_PLAYING);
    rkau_context_destroy(context);
    CHECK(host.allocator.live_allocations() == 0);
}

namespace {

// A stream interface that calls the mix functions of the C API from its
// open callback, then opens the file of the memory streams.
struct MixCallingStreams {
    TestHost* host = nullptr;
    rkau_context* context = nullptr;
    rkau_stream_interface inner{};
    std::vector<rkau_result> loads;
    std::vector<rkau_result> pauses;

    static rkau_result open(void* user_data, const char* path, std::size_t path_length,
                            void** out_stream, std::uint64_t* out_size) noexcept {
        auto& self = *static_cast<MixCallingStreams*>(user_data);
        // The event load opens the stream once before the test knows the
        // context: only the opens of the plays call the C API.
        if (self.context != nullptr) {
            self.loads.push_back(rkau_mix_load(self.context, "mix.toml", 8));
            rkau_bus_id bus = 0;
            rkau_bus_find(self.context, "game", 4, &bus);
            self.pauses.push_back(rkau_bus_set_paused(self.context, bus, 1));
        }
        return self.inner.open(self.inner.user_data, path, path_length, out_stream, out_size);
    }
    static rkau_result read(void* user_data, void* stream, std::uint64_t offset, void* buffer,
                            std::size_t size, rkau_stream_request* request) noexcept {
        const auto& self = *static_cast<MixCallingStreams*>(user_data);
        return self.inner.read(self.inner.user_data, stream, offset, buffer, size, request);
    }
    static void close(void* user_data, void* stream) noexcept {
        const auto& self = *static_cast<MixCallingStreams*>(user_data);
        self.inner.close(self.inner.user_data, stream);
    }
};

} // namespace

TEST_CASE("mix source stream callback cannot load a mix, and its bus pause applies later") {
    TestHost host;
    const std::string ramp = ramp_wav();
    host.files.add("ramp.wav", ramp);
    host.streams.add("ramp.wav", ramp);
    host.files.add("mix.toml", std::string(mix_file));
    host.files.add("events.toml",
                   "[events.step]\nsounds = ['ramp.wav']\nload = 'stream'\nbus = 'game'\n");
    MixCallingStreams streams;
    streams.host = &host;
    streams.inner = host.streams.interface();
    rkau_context_desc desc = host.context_desc();
    desc.streams = rkau_stream_interface{
        .user_data = &streams,
        .open = &MixCallingStreams::open,
        .read = &MixCallingStreams::read,
        .close = &MixCallingStreams::close,
    };
    streams.context = make_context(desc);
    REQUIRE(streams.context != nullptr);
    const rkau_instance instance = play_event(streams.context, "step");
    REQUIRE(instance != 0);
    std::vector<float> block(std::size_t{1024} * 2);
    for (int step = 0; step < 4; ++step) {
        rkau_context_update(streams.context, 0.0F);
        rkau_context_render(streams.context, block.data(), 1024);
    }
    REQUIRE(!streams.loads.empty());
    CHECK(std::ranges::all_of(
        streams.loads, [](rkau_result result) { return result == RKAU_ERROR_INVALID_ARGUMENT; }));
    CHECK(
        std::ranges::all_of(streams.pauses, [](rkau_result result) { return result == RKAU_OK; }));
    // The pause from the callback went to the audio thread: the bus is
    // silent now, and the instance still plays.
    CHECK(peak(block) == 0.0F);
    rkau_instance_state state = RKAU_INSTANCE_STATE_ENDED;
    CHECK(rkau_instance_get_state(streams.context, instance, &state) == RKAU_OK);
    CHECK(state == RKAU_INSTANCE_STATE_PLAYING);
    rkau_instance_stop(streams.context, instance, 0.0F);
    rkau_context_update(streams.context, 0.0F);
    rkau_context_render(streams.context, block.data(), 256);
    rkau_context_update(streams.context, 0.0F);
    CHECK(rkau_context_destroy(streams.context) == RKAU_OK);
    CHECK(host.allocator.live_allocations() == 0);
}
