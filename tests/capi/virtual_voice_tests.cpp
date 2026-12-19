// Tests of virtual voices through the C API: which instances get a real
// voice, and how an instance that had none comes back
// (docs/adr/0016-virtual-voices.md).
#include "byte_decoder.hpp"
#include "example_plugins.h"
#include "golden_audio.hpp"
#include "golden_wav.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"
#include "tone_measure.hpp"
#include "wav_bytes.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::TestHost;
using rakit::test::WavEncoding;
using rakit::test::WavSpec;

namespace {

constexpr rkau_instance_state ended = RKAU_INSTANCE_STATE_ENDED;
constexpr rkau_instance_state playing = RKAU_INSTANCE_STATE_PLAYING;
constexpr rkau_instance_state is_virtual = RKAU_INSTANCE_STATE_VIRTUAL;
constexpr rkau_instance_state stopping = RKAU_INSTANCE_STATE_STOPPING;

// The ramp of a voice that becomes virtual or real: 5 ms at 48 kHz.
constexpr std::size_t ramp_frames = 240;

// A float mono WAV file of `frames` frames of `value`.
std::string flat_wav(std::size_t frames, double value) {
    return rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32},
                                 std::vector<double>(frames, value));
}

// A float mono WAV file of one second of a 40 Hz sine at 0.9.
std::string bass_wav() {
    constexpr double radians = 2.0 * std::numbers::pi * 40.0 / 48000.0;
    std::vector<double> samples(48000);
    for (std::size_t frame = 0; frame < samples.size(); ++frame) {
        samples[frame] = 0.9 * std::sin(radians * static_cast<double>(frame));
    }
    return rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32}, samples);
}

struct Notified {
    rkau_notification_type type = 0;
    rkau_instance instance = 0;
    std::uint32_t marker = 0;
};

struct Limits {
    std::uint32_t voices = 0;
    std::uint32_t instances = 0;
    std::uint32_t decoders = 0;
    std::uint32_t commands = 0;
    std::uint32_t streams = 0;
};

// A context with small pools, the sounds of these tests, and a list of the
// notifications. The sounds: one.wav, quarter.wav (constant, one second),
// ramp.wav (its frames tell the play position, one second), silence.wav, and
// the Vorbis, IMA ADPCM and raw PCM files of the golden folder, with the
// example raw PCM decoder plug-in, and units.tst of a test decoder plug-in
// whose seeks give frames to drop.
class Scene {
  public:
    Scene(const Limits& limits, std::string_view events, std::string_view mix = {}) {
        host_.files.add("one.wav", flat_wav(48000, 1.0));
        host_.files.add("quarter.wav", flat_wav(48000, 0.25));
        host_.files.add("short.wav", flat_wav(4800, 0.25));
        host_.files.add("empty.wav", flat_wav(0, 0.0));
        host_.files.add("silence.wav", flat_wav(480, 0.0));
        host_.files.add("ramp.wav", rakit::test::ramp_wav(48000));
        host_.files.add("bass.wav", bass_wav());
        host_.files.add("tone.ogg", rakit::test::golden_bytes("input_vorbis_tone_mono.ogg"));
        host_.files.add("chord.ogg", rakit::test::golden_bytes("input_vorbis_chord_stereo.ogg"));
        host_.files.add("loop.ogg", rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg"));
        host_.files.add("low.wav", rakit::test::golden_bytes("input_tone_24k_float_mono.wav"));
        host_.files.add("ima.wav", rakit::test::golden_bytes("input_adpcm_chord_stereo.wav"));
        host_.files.add("ima_loop.wav", rakit::test::golden_bytes("input_adpcm_loop_stereo.wav"));
        host_.files.add("tone.pcm", rakit::test::golden_bytes("input_tone_16bit_mono.pcm"));
        host_.files.add("units.tst", rakit::test::byte_file(48000));
        host_.files.add("events.toml", std::string(events));
        host_.streams.add("stream.wav", flat_wav(48000, 0.25));
        host_.streams.add("stream_two.wav", flat_wav(48000, 0.5));
        rkau_context_desc desc = host_.context_desc();
        desc.max_voices = limits.voices;
        desc.max_instances = limits.instances;
        desc.max_decoders = limits.decoders;
        desc.max_commands = limits.commands;
        desc.max_streams = limits.streams;
        desc.streams = host_.streams.interface();
        desc.notifications = rkau_notification_callback{.user_data = this, .notify = &notify};
        result_ = rkau_context_create(&desc, &context_);
        if (result_ == RKAU_OK) {
            result_ = example_raw_pcm_register(context_);
        }
        if (result_ == RKAU_OK) {
            units_.unit = 5;
            units_.priming = 3;
            const rkau_decoder_desc units = units_.desc();
            result_ = rkau_decoder_register(context_, &units);
        }
        if (result_ == RKAU_OK && !mix.empty()) {
            host_.files.add("mix.toml", std::string(mix));
            result_ = rkau_mix_load(context_, "mix.toml", 8);
        }
        if (result_ == RKAU_OK) {
            result_ = rkau_event_file_load(context_, "events.toml", 11);
        }
    }
    ~Scene() { rkau_context_destroy(context_); }
    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;
    Scene(Scene&&) = delete;
    Scene& operator=(Scene&&) = delete;

    [[nodiscard]] bool ok() const noexcept { return result_ == RKAU_OK; }
    [[nodiscard]] rkau_context* get() const noexcept { return context_; }
    [[nodiscard]] rkau_result last() const noexcept { return last_; }

    rkau_instance play(std::string_view name) {
        rkau_event_id event = 0;
        rkau_instance instance = 0;
        last_ = rkau_event_find(context_, name.data(), name.size(), &event);
        if (last_ == RKAU_OK) {
            last_ = rkau_event_play(context_, event, &instance);
        }
        return instance;
    }
    [[nodiscard]] rkau_instance_state state(rkau_instance instance) const {
        rkau_instance_state state = 99;
        rkau_instance_get_state(context_, instance, &state);
        return state;
    }
    void stop(rkau_instance instance, float fade = 0.0F) const {
        rkau_instance_stop(context_, instance, fade);
    }
    void update(float seconds = 0.0F) const { rkau_context_update(context_, seconds); }
    void place(rkau_instance instance, float distance) const {
        rkau_instance_position position{};
        position.struct_size = sizeof position;
        position.position.z = -distance;
        rkau_instance_set_position(context_, instance, &position);
    }
    void set_param(rkau_instance instance, std::string_view name, float value) const {
        rkau_param_id param = 0;
        rkau_param_find(context_, name.data(), name.size(), &param);
        rkau_instance_set_param(context_, instance, param, value);
    }
    void pause(std::string_view name, bool paused) const {
        rkau_bus_id bus = 0;
        rkau_bus_find(context_, name.data(), name.size(), &bus);
        rkau_bus_set_paused(context_, bus, paused ? 1 : 0);
    }

    // Makes the start of the audio of loop.ogg unreadable: only a voice that
    // does not start again can play on.
    void damage_loop_start() {
        const std::string file = rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg");
        host_.files.damage("loop.ogg", file.rfind("OggS"), 27);
    }

    // Both channels of the next `frames` frames, interleaved.
    [[nodiscard]] std::vector<float> render(std::size_t frames) const {
        std::vector<float> samples(frames * 2);
        rkau_context_render(context_, samples.data(), static_cast<std::uint32_t>(frames));
        return samples;
    }
    [[nodiscard]] std::vector<float> left(std::size_t frames) const {
        const std::vector<float> samples = render(frames);
        std::vector<float> channel(frames);
        for (std::size_t frame = 0; frame < frames; ++frame) {
            channel[frame] = samples[frame * 2];
        }
        return channel;
    }
    // Renders `frames` frames in blocks of 512 with an update before each.
    void run(std::size_t frames) const {
        while (frames > 0) {
            const std::size_t count = std::min<std::size_t>(frames, 512);
            update(static_cast<float>(count) / 48000.0F);
            static_cast<void>(render(count));
            frames -= count;
        }
    }
    [[nodiscard]] std::size_t count(rkau_notification_type type) const {
        return static_cast<std::size_t>(std::ranges::count(notified_, type, &Notified::type));
    }

    [[nodiscard]] const std::vector<Notified>& notified() const noexcept { return notified_; }

  private:
    static void notify(void* user_data, const rkau_notification* notification) {
        static_cast<Scene*>(user_data)->notified_.push_back(Notified{
            .type = notification->type,
            .instance = notification->instance,
            .marker = notification->marker_id,
        });
    }

    TestHost host_;
    rakit::test::ByteDecoder units_;
    std::vector<Notified> notified_;
    rkau_context* context_ = nullptr;
    rkau_result result_ = RKAU_ERROR_INVALID_ARGUMENT;
    rkau_result last_ = RKAU_OK;
};

// An event that plays `sound` in a loop, and "guard": silence with a higher
// priority, which takes the only voice of a scene while it plays.
std::string guarded(std::string_view sound, std::string_view keys = {}) {
    return std::string("[events.a]\nsounds = ['")
        .append(sound)
        .append("']\n")
        .append(keys)
        .append("[events.guard]\nsounds = ['silence.wav']\nloop = true\npriority = 200\n");
}

} // namespace

TEST_CASE("virtual voices: the highest priority gets a real voice, then the loudest") {
    Scene scene(Limits{.voices = 3}, "[events.low]\nsounds = ['one.wav']\npriority = 10\n"
                                     "[events.loud]\nsounds = ['one.wav']\nvolume_db = -6\n"
                                     "[events.soft]\nsounds = ['one.wav']\nvolume_db = -12\n"
                                     "[events.softest]\nsounds = ['one.wav']\nvolume_db = -18\n"
                                     "[events.high]\nsounds = ['one.wav']\nvolume_db = -30\n"
                                     "priority = 200\n");
    REQUIRE(scene.ok());
    const rkau_instance softest = scene.play("softest");
    const rkau_instance low = scene.play("low");
    const rkau_instance high = scene.play("high");
    const rkau_instance soft = scene.play("soft");
    const rkau_instance loud = scene.play("loud");
    REQUIRE(scene.last() == RKAU_OK);
    // Each one plays until the update chooses.
    CHECK(scene.state(low) == playing);
    scene.update();
    CHECK(scene.state(high) == playing);
    CHECK(scene.state(loud) == playing);
    CHECK(scene.state(soft) == playing);
    CHECK(scene.state(softest) == is_virtual);
    CHECK(scene.state(low) == is_virtual);
    // Only the real ones make a sound.
    const double wanted =
        std::pow(10.0, -30.0 / 20.0) + std::pow(10.0, -6.0 / 20.0) + std::pow(10.0, -12.0 / 20.0);
    CHECK(std::abs(static_cast<double>(scene.left(16)[8]) - wanted) < 1e-5);
    // A voice that gets free goes to the next one in the order.
    scene.stop(soft);
    scene.update();
    CHECK(scene.state(softest) == playing);
    CHECK(scene.state(low) == is_virtual);
}

TEST_CASE("virtual voices: of equal instances, the oldest keeps the voice") {
    Scene scene(Limits{.voices = 1}, "[events.a]\nsounds = ['one.wav']\n");
    REQUIRE(scene.ok());
    const rkau_instance first = scene.play("a");
    const rkau_instance second = scene.play("a");
    const rkau_instance third = scene.play("a");
    scene.update();
    CHECK(scene.state(first) == playing);
    CHECK(scene.state(second) == is_virtual);
    CHECK(scene.state(third) == is_virtual);
    scene.stop(first);
    scene.update();
    CHECK(scene.state(second) == playing);
    CHECK(scene.state(third) == is_virtual);
}

TEST_CASE("virtual voices: a virtual instance must be 3 dB louder to take a voice") {
    Scene scene(Limits{.voices = 1},
                "[events.still]\nsounds = ['one.wav']\nvolume_db = -20\n"
                "[events.moves]\nsounds = ['one.wav']\nparams.x = {range = [-40, 0]}\n"
                "curves = [{param = 'x', target = 'volume_db', points = [[-40, -40], [0, 0]]}]\n");
    REQUIRE(scene.ok());
    const rkau_instance still = scene.play("still");
    const rkau_instance moves = scene.play("moves");
    const auto move_to = [&](float volume) {
        scene.set_param(moves, "x", volume);
        scene.run(1024);
    };
    move_to(-30.0F);
    CHECK(scene.state(still) == playing);
    move_to(-17.1F);
    CHECK(scene.state(still) == playing);
    CHECK(scene.state(moves) == is_virtual);
    move_to(-16.9F);
    CHECK(scene.state(still) == is_virtual);
    CHECK(scene.state(moves) == playing);
    // Back, the same margin is for the other one.
    move_to(-22.9F);
    CHECK(scene.state(moves) == playing);
    move_to(-23.1F);
    CHECK(scene.state(moves) == is_virtual);
    CHECK(scene.state(still) == playing);
}

TEST_CASE("virtual voices: an instance below -80 dB is virtual also when voices are free") {
    const Limits defaults;
    Scene scene(defaults, "[events.a]\nsounds = ['one.wav']\nvolume_db = -79.9\n"
                          "[events.b]\nsounds = ['one.wav']\nvolume_db = -80.1\n"
                          "[events.far]\nsounds = ['one.wav']\n"
                          "spatial = {attenuation = 'linear', max_distance = 50}\n"
                          "[events.swell]\nsounds = ['one.wav']\nfade_in = 1\n");
    REQUIRE(scene.ok());
    const rkau_instance audible = scene.play("a");
    const rkau_instance silent = scene.play("b");
    const rkau_instance far = scene.play("far");
    const rkau_instance swell = scene.play("swell");
    scene.place(far, 60.0F);
    scene.update();
    CHECK(scene.state(audible) == playing);
    CHECK(scene.state(silent) == is_virtual);
    CHECK(scene.state(far) == is_virtual);
    // A fade in starts at silence, but the instance will be heard.
    CHECK(scene.state(swell) == playing);
    scene.place(far, 1.0F);
    scene.update();
    CHECK(scene.state(far) == playing);
}

TEST_CASE("virtual voices: the volumes of the buses count, with snapshots and ducking") {
    Scene scene(Limits{.voices = 1},
                "[events.a]\nsounds = ['one.wav']\nloop = true\nbus = 'inner'\n"
                "[events.b]\nsounds = ['one.wav']\nloop = true\nvolume_db = -15\n",
                "[bus.outer]\nvolume_db = -6\n[bus.inner]\nparent = 'outer'\nvolume_db = -6\n"
                "[snapshot.quiet]\nfade_ms = 0\n[snapshot.quiet.bus.outer]\nvolume_db = -20\n");
    REQUIRE(scene.ok());
    const rkau_instance on_bus = scene.play("a");
    const rkau_instance on_master = scene.play("b");
    scene.update();
    // -12 dB against -15 dB.
    CHECK(scene.state(on_bus) == playing);
    CHECK(scene.state(on_master) == is_virtual);
    rkau_snapshot_id quiet = 0;
    REQUIRE(rkau_snapshot_find(scene.get(), "quiet", 5, &quiet) == RKAU_OK);
    REQUIRE(rkau_snapshot_set_active(scene.get(), quiet, 1) == RKAU_OK);
    scene.run(1024);
    // -26 dB against -15 dB.
    CHECK(scene.state(on_bus) == is_virtual);
    CHECK(scene.state(on_master) == playing);
}

TEST_CASE("virtual voices: ducking makes an instance quieter, and a virtual one ducks nothing") {
    constexpr std::string_view mix = "[bus.music]\n[bus.dialog]\n[[ducking]]\nwhen = 'dialog'\n"
                                     "target = 'music'\namount_db = 20\nattack_ms = 0\n"
                                     "release_ms = 0\n";
    constexpr std::string_view events =
        "[events.music]\nsounds = ['quarter.wav']\nloop = true\nbus = 'music'\n"
        "[events.other]\nsounds = ['silence.wav']\nloop = true\nvolume_db = -10\n"
        "[events.line]\nsounds = ['silence.wav']\nloop = true\nbus = 'dialog'\n"
        "[events.far_line]\nsounds = ['silence.wav']\nloop = true\nbus = 'dialog'\n"
        "volume_db = -90\n";
    Scene scene(Limits{.voices = 2}, events, mix);
    REQUIRE(scene.ok());
    const rkau_instance music = scene.play("music");
    const rkau_instance other = scene.play("other");
    const rkau_instance far_line = scene.play("far_line");
    scene.run(1024);
    CHECK(scene.state(far_line) == is_virtual);
    CHECK(scene.state(music) == playing);
    CHECK(scene.left(16)[8] == 0.25F);
    // The line that plays ducks the music to -20 dB, below the other sound.
    const rkau_instance line = scene.play("line");
    scene.run(2048);
    CHECK(scene.state(line) == playing);
    CHECK(scene.state(other) == playing);
    CHECK(scene.state(music) == is_virtual);
}

namespace {

struct GapSound {
    std::string_view file;
    std::string_view keys;
    // The time without a voice.
    std::size_t frames = 0;
};

// Plays `sound` in `scene`, with a higher sound on top for `sound.frames`
// frames, and gives the output after it. `state` gets the state of the sound
// at the end of that time.
std::vector<float> play_with_gap(Scene& scene, const GapSound& sound, rkau_instance_state& state) {
    const rkau_instance instance = scene.play("a");
    scene.run(777);
    const rkau_instance guard = scene.play("guard");
    scene.run(sound.frames);
    state = scene.state(instance);
    scene.stop(guard);
    scene.update();
    CHECK(scene.state(instance) == playing);
    return scene.render(2048);
}

// The number of samples of `actual` that are not those of `wanted` with a
// fade in over 5 ms. After the fade, each sample must be the same.
std::size_t count_different(const std::vector<float>& actual, const std::vector<float>& wanted) {
    std::size_t different = 0;
    for (std::size_t sample = 0; sample < actual.size(); ++sample) {
        const std::size_t frame = sample / 2;
        const float gain =
            std::min(1.0F, static_cast<float>(frame + 1) / static_cast<float>(ramp_frames));
        const float tolerance = frame < ramp_frames ? 1e-6F : 0.0F;
        different += std::abs(actual[sample] - (wanted[sample] * gain)) > tolerance ? 1U : 0U;
    }
    return different;
}

} // namespace

TEST_CASE("virtual voices: an instance that comes back plays on at the exact position") {
    // The time without a voice is in the first pass, or goes over the end of
    // one or more passes of a loop.
    constexpr std::array<GapSound, 18> sounds{
        GapSound{.file = "ramp.wav", .keys = "", .frames = 5000},
        GapSound{.file = "ramp.wav", .keys = "loop = true\n", .frames = 100000},
        GapSound{.file = "tone.ogg", .keys = "", .frames = 7001},
        GapSound{.file = "chord.ogg", .keys = "pitch_semitones = 5\n", .frames = 3333},
        GapSound{.file = "loop.ogg", .keys = "loop = true\n", .frames = 61234},
        GapSound{
            .file = "loop.ogg",
            .keys = "loop = true\npitch_semitones = -7\n",
            .frames = 30001,
        },
        GapSound{.file = "ima.wav", .keys = "", .frames = 4567},
        GapSound{.file = "ima.wav", .keys = "pitch_semitones = 3.3\n", .frames = 2000},
        GapSound{.file = "ima_loop.wav", .keys = "loop = true\n", .frames = 50001},
        GapSound{.file = "ramp.wav", .keys = "pitch_semitones = -2.5\n", .frames = 9999},
        // Back in the middle of the fade in.
        GapSound{.file = "ramp.wav", .keys = "fade_in = 0.5\n", .frames = 9999},
        // Back after the first frame of the second pass, where the frame before
        // it is the last one of the first pass.
        GapSound{
            .file = "loop.ogg",
            .keys = "loop = true\npitch_semitones = -12\n",
            .frames = 23224,
        },
        // A file of a decoder plug-in.
        GapSound{.file = "tone.pcm", .keys = "", .frames = 5001},
        GapSound{.file = "tone.pcm", .keys = "pitch_semitones = 3.3\n", .frames = 2000},
        GapSound{.file = "tone.pcm", .keys = "loop = true\n", .frames = 30001},
        // Seeks into the middle of a unit of 5 frames.
        GapSound{.file = "units.tst", .keys = "", .frames = 5001},
        GapSound{.file = "units.tst", .keys = "pitch_semitones = 3.3\n", .frames = 2000},
        GapSound{.file = "units.tst", .keys = "loop = true\n", .frames = 50003},
    };
    for (const GapSound& sound : sounds) {
        const std::string events = guarded(sound.file, sound.keys);
        Scene scene(Limits{.voices = 1}, events);
        // The same calls with enough voices: the instance always plays.
        Scene reference(Limits{.voices = 2}, events);
        REQUIRE(scene.ok());
        REQUIRE(reference.ok());
        rkau_instance_state state = ended;
        const std::vector<float> actual = play_with_gap(scene, sound, state);
        CHECK(state == is_virtual);
        const std::vector<float> wanted = play_with_gap(reference, sound, state);
        CHECK(state == playing);
        CHECK(rakit::test::peak(wanted) > 0.0F);
        CHECK(count_different(actual, wanted) == 0);
    }
}

TEST_CASE("virtual voices: an instance that loses its voice and comes back plays as the golden") {
    Scene scene(Limits{.voices = 1}, guarded("low.wav", "pitch_semitones = 5\n"));
    REQUIRE(scene.ok());
    REQUIRE(scene.play("a") != 0);
    scene.update();
    std::vector<float> played = scene.render(1000);
    const auto add = [&](std::size_t frames) {
        scene.update();
        const std::vector<float> next = scene.render(frames);
        played.insert(played.end(), next.begin(), next.end());
    };
    const rkau_instance guard = scene.play("guard");
    add(3000);
    scene.stop(guard);
    add(5600);
    CHECK(rakit::test::matches_golden_wav(
        RAKIT_AUDIO_GOLDEN_DIR, "event_virtual_resume",
        rakit::test::WavAudio{.sample_rate = 48000, .channel_count = 2, .samples = played}));
}

TEST_CASE("virtual voices: an instance that loses its voice fades out over 5 ms") {
    Scene scene(Limits{.voices = 1}, guarded("one.wav", "loop = true\n"));
    REQUIRE(scene.ok());
    const rkau_instance instance = scene.play("a");
    scene.run(512);
    scene.play("guard");
    scene.update();
    CHECK(scene.state(instance) == is_virtual);
    const std::vector<float> left = scene.left(600);
    std::size_t different = 0;
    for (std::size_t frame = 0; frame < left.size(); ++frame) {
        const float wanted =
            frame < ramp_frames ? 1.0F - (static_cast<float>(frame + 1) / 240.0F) : 0.0F;
        different += std::abs(left[frame] - wanted) > 1e-6F ? 1U : 0U;
    }
    CHECK(different == 0);
}

TEST_CASE("virtual voices: an instance that starts with a voice has no fade in of its own") {
    Scene scene(Limits{.voices = 1}, guarded("one.wav"));
    REQUIRE(scene.ok());
    const rkau_instance guard = scene.play("guard");
    scene.update();
    const rkau_instance instance = scene.play("a");
    // It starts with no voice, and gets one before the mixer plays a block.
    scene.update();
    CHECK(scene.state(instance) == is_virtual);
    scene.stop(guard);
    scene.update();
    CHECK(scene.state(instance) == playing);
    CHECK(scene.left(8)[0] == 1.0F);
}

TEST_CASE("virtual voices: a change that turns back in the fade keeps the sound smooth") {
    Scene scene(Limits{.voices = 1}, guarded("one.wav", "loop = true\n"));
    REQUIRE(scene.ok());
    const rkau_instance instance = scene.play("a");
    scene.run(512);
    const rkau_instance guard = scene.play("guard");
    scene.update();
    std::vector<float> left = scene.left(100);
    scene.stop(guard);
    scene.update();
    CHECK(scene.state(instance) == playing);
    const std::vector<float> rest = scene.left(400);
    left.insert(left.end(), rest.begin(), rest.end());
    CHECK(rakit::test::largest_step(left) < 1.01F / 240.0F);
    CHECK(left[99] < 0.6F);
    CHECK(left.back() == 1.0F);
}

namespace {

// Plays `file` in two scenes, in one of them with no voice, until it ends in
// the other one. Both must end it in the same block.
void check_end(std::string_view file) {
    const std::string events = guarded(file);
    Scene scene(Limits{.voices = 1}, events);
    Scene reference(Limits{.voices = 2}, events);
    REQUIRE(scene.ok());
    REQUIRE(reference.ok());
    scene.play("guard");
    reference.play("guard");
    const rkau_instance instance = scene.play("a");
    REQUIRE(reference.play("a") == instance);
    std::size_t blocks = 0;
    std::size_t wrong_states = 0;
    while (reference.state(instance) != ended && blocks < 2000) {
        wrong_states += scene.state(instance) == (blocks == 0 ? playing : is_virtual) ? 0U : 1U;
        scene.run(64);
        reference.run(64);
        ++blocks;
    }
    CHECK(wrong_states == 0);
    CHECK(blocks > 10);
    CHECK(scene.state(instance) == ended);
    REQUIRE(scene.notified().size() == 1);
    CHECK(scene.notified()[0].type == RKAU_NOTIFICATION_ENDED);
    CHECK(scene.notified()[0].instance == instance);
}

} // namespace

TEST_CASE("virtual voices: a virtual instance ends in its time, with its notification") {
    for (const std::string_view file : {"short.wav", "tone.ogg", "ima.wav"}) {
        check_end(file);
    }
}

namespace {

// The output of "a" after its parameter x changed two times while "guard"
// had the voice.
std::vector<float> play_with_changes(Scene& scene) {
    const rkau_instance instance = scene.play("a");
    scene.run(512);
    const rkau_instance guard = scene.play("guard");
    scene.run(512);
    scene.set_param(instance, "x", 0.5F);
    scene.run(2048);
    scene.set_param(instance, "x", 1.0F);
    scene.run(4096);
    scene.stop(guard);
    scene.run(512);
    return scene.render(512);
}

} // namespace

TEST_CASE("virtual voices: the pitch and the volume move on while an instance is virtual") {
    constexpr std::string_view keys =
        "loop = true\nparams.x = {range = [0, 1], default = 0}\n"
        "curves = [{param = 'x', target = 'pitch_semitones', points = [[0, 0], [1, 12]]},\n"
        "{param = 'x', target = 'volume_db', points = [[0, 0], [1, -6]]}]\n";
    for (const std::string_view file : {"ramp.wav", "loop.ogg", "ima_loop.wav"}) {
        const std::string events = guarded(file, keys);
        Scene scene(Limits{.voices = 1}, events);
        Scene reference(Limits{.voices = 2}, events);
        REQUIRE(scene.ok());
        REQUIRE(reference.ok());
        const std::vector<float> actual = play_with_changes(scene);
        CHECK(rakit::test::max_difference(actual, play_with_changes(reference)) == 0.0F);
        CHECK(rakit::test::peak(actual) > 0.0F);
    }
}

namespace {

// The output of "a" after its pitch changed `late` frames after it lost its
// voice, and then in the update in which it got the voice back.
std::vector<float> play_with_pitch_changes(Scene& scene, std::size_t late) {
    const rkau_instance instance = scene.play("a");
    scene.run(1024);
    rkau_instance guard = scene.play("guard");
    if (late > 0) {
        scene.update();
        static_cast<void>(scene.render(late));
    }
    scene.set_param(instance, "x", 5.0F);
    scene.run(2048);
    scene.set_param(instance, "x", 9.0F);
    scene.stop(guard);
    scene.run(1024);
    // The time without a voice, with the last pitch.
    guard = scene.play("guard");
    scene.run(4096);
    scene.stop(guard);
    scene.update();
    return scene.render(1024);
}

void check_pitch_changes(std::string_view sound, std::size_t late) {
    const std::string events = guarded(sound, "loop = true\nparams.x = {range = [0, 12]}\n"
                                              "curves = [{param = 'x', target = 'pitch_semitones', "
                                              "points = [[0, 0], [12, 12]]}]\n");
    Scene scene(Limits{.voices = 1}, events);
    Scene reference(Limits{.voices = 2}, events);
    REQUIRE(scene.ok());
    REQUIRE(reference.ok());
    const std::vector<float> actual = play_with_pitch_changes(scene, late);
    const std::vector<float> wanted = play_with_pitch_changes(reference, late);
    CHECK(rakit::test::peak(wanted) > 0.0F);
    CHECK(count_different(actual, wanted) == 0);
}

} // namespace

TEST_CASE("virtual voices: the position is exact when the pitch changes with the voice") {
    for (const std::string_view sound : {"ramp.wav", "loop.ogg", "ima_loop.wav"}) {
        check_pitch_changes(sound, 0);
        check_pitch_changes(sound, 100);
    }
}

TEST_CASE("virtual voices: a sound with a filter loses its voice with no click") {
    // A 3D sound and a 2D one take different paths through the mixer.
    for (const std::string_view spatial : {"", "spatial = {min_distance = 10}\n"}) {
        Scene scene(
            Limits{.voices = 1},
            guarded("bass.wav", std::string("loop = true\nparams.x = {range = [0, 1]}\n"
                                            "curves = [{param = 'x', target = 'low_pass_hz', "
                                            "points = [[0, 100]]}]\n")
                                    .append(spatial)));
        REQUIRE(scene.ok());
        scene.play("a");
        // The end of the fade is near a peak of the filtered sine.
        scene.run(4800 + 512);
        scene.play("guard");
        scene.update();
        const std::vector<float> left = scene.left(600);
        CHECK(std::abs(left[0]) > 0.1F);
        CHECK(rakit::test::largest_step(left) < 0.01F);
        CHECK(left[ramp_frames] == 0.0F);
    }
}

TEST_CASE("virtual voices: the pause of a bus with a filtered sound makes no click") {
    Scene scene(Limits{.voices = 1},
                "[events.a]\nsounds = ['bass.wav']\nloop = true\nbus = 'game'\n"
                "params.x = {range = [0, 1]}\n"
                "curves = [{param = 'x', target = 'low_pass_hz', points = [[0, 100]]}]\n",
                "[bus.game]\n");
    REQUIRE(scene.ok());
    scene.play("a");
    scene.run(4800 + 512);
    scene.pause("game", true);
    scene.update();
    const std::vector<float> left = scene.left(600);
    CHECK(std::abs(left[0]) > 0.1F);
    CHECK(rakit::test::largest_step(left) < 0.01F);
}

TEST_CASE("virtual voices: a sound that is heard only through a send keeps its voice") {
    Scene scene(Limits{.voices = 1},
                "[events.a]\nsounds = ['one.wav']\nloop = true\nbus = 'fx'\n"
                "[events.b]\nsounds = ['one.wav']\nloop = true\nvolume_db = -15\n",
                "[bus.hall]\nvolume_db = -4\n[bus.dry]\nvolume_db = -90\n"
                "[bus.fx]\nparent = 'dry'\nvolume_db = -2\n[bus.fx.sends]\nhall = -6\n");
    REQUIRE(scene.ok());
    const rkau_instance sent = scene.play("a");
    const rkau_instance direct = scene.play("b");
    scene.update();
    // -12 dB through the send against -15 dB.
    CHECK(scene.state(sent) == playing);
    CHECK(scene.state(direct) == is_virtual);
    CHECK(std::abs(scene.left(16)[8] - 0.2512F) < 1e-3F);
}

TEST_CASE("virtual voices: a new instance with a fade in takes the voice of the one it stops") {
    Scene scene(Limits{.voices = 1}, "[events.a]\nsounds = ['one.wav']\nloop = true\n"
                                     "fade_in = 1\nfade_out = 1\nmax_instances = 1\n"
                                     "at_limit = 'stop_oldest'\n");
    REQUIRE(scene.ok());
    const rkau_instance first = scene.play("a");
    scene.run(4800);
    const rkau_instance second = scene.play("a");
    scene.update();
    CHECK(scene.state(second) == playing);
    scene.run(1024);
    CHECK(scene.state(first) == ended);
}

TEST_CASE("virtual voices: a loop with no frames ends while it is virtual") {
    Scene scene(Limits{.voices = 1}, guarded("empty.wav", "loop = true\n"));
    REQUIRE(scene.ok());
    scene.play("guard");
    const rkau_instance instance = scene.play("a");
    scene.run(1024);
    CHECK(scene.state(instance) == ended);
}

TEST_CASE("virtual voices: an instance that started virtual fades in when it gets a voice") {
    Scene scene(Limits{.voices = 1}, guarded("one.wav"));
    REQUIRE(scene.ok());
    const rkau_instance guard = scene.play("guard");
    scene.play("a");
    scene.run(1024);
    scene.stop(guard);
    scene.update();
    const std::vector<float> left = scene.left(512);
    CHECK(left[0] < 0.01F);
    CHECK(left[ramp_frames] == 1.0F);
}

namespace {

// The output of the 3D event "a" that moved to the other side, with
// another filter cutoff, while "guard" had the voice.
std::vector<float> play_with_move(Scene& scene) {
    const rkau_instance instance = scene.play("a");
    const auto set = [&](float side, float cutoff) {
        rkau_instance_position position{};
        position.struct_size = sizeof position;
        position.position.x = side;
        rkau_instance_set_position(scene.get(), instance, &position);
        scene.set_param(instance, "x", cutoff);
    };
    set(-2.0F, 0.0F);
    scene.run(2048);
    const rkau_instance guard = scene.play("guard");
    scene.run(1024);
    set(2.0F, 1.0F);
    scene.run(8192);
    scene.stop(guard);
    scene.update();
    // The fade in, and the time of the new filter to settle.
    static_cast<void>(scene.render(1024));
    return scene.render(512);
}

} // namespace

TEST_CASE("virtual voices: a move and a filter change show when the instance comes back") {
    const std::string events =
        guarded("loop.ogg", "loop = true\nspatial = {doppler = 0}\nparams.x = {range = [0, 1]}\n"
                            "curves = [{param = 'x', target = 'low_pass_hz', "
                            "points = [[0, 300], [1, 9000]]}]\n");
    Scene scene(Limits{.voices = 1}, events);
    Scene reference(Limits{.voices = 2}, events);
    REQUIRE(scene.ok());
    REQUIRE(reference.ok());
    const std::vector<float> actual = play_with_move(scene);
    CHECK(rakit::test::max_difference(actual, play_with_move(reference)) < 1e-5F);
    CHECK(rakit::test::peak(actual) > 0.05F);
}

TEST_CASE("virtual voices: a value that changes in the fade holds when the instance comes back") {
    Scene scene(Limits{.voices = 1},
                guarded("one.wav", "loop = true\nparams.x = {range = [0, 1]}\n"
                                   "curves = [{param = 'x', target = 'volume_db', "
                                   "points = [[0, 0], [1, -6.0206]]}]\n"));
    REQUIRE(scene.ok());
    const rkau_instance instance = scene.play("a");
    scene.run(512);
    const rkau_instance guard = scene.play("guard");
    scene.update();
    static_cast<void>(scene.render(100));
    scene.set_param(instance, "x", 1.0F);
    scene.stop(guard);
    scene.update();
    const std::vector<float> left = scene.left(512);
    CHECK(left[0] > 0.5F);
    CHECK(std::abs(left[500] - 0.5F) < 1e-5F);
}

TEST_CASE("virtual voices: a play that finds no stream does not move the pick on") {
    Scene scene(Limits{.streams = 1},
                "[events.a]\nsounds = ['stream.wav']\nload = 'stream'\nloop = true\n"
                "[events.b]\nsounds = ['stream.wav', 'stream_two.wav']\nload = 'stream'\n"
                "pick = 'sequence'\n");
    REQUIRE(scene.ok());
    const rkau_instance first = scene.play("a");
    scene.run(512);
    CHECK(scene.play("b") == 0);
    CHECK(scene.last() == RKAU_ERROR_POOL_FULL);
    scene.stop(first);
    scene.run(1024);
    CHECK(scene.play("b") != 0);
    scene.run(1024);
    CHECK(scene.left(8)[4] == 0.25F);
}

TEST_CASE("virtual voices: a virtual instance counts for the limit, and its stop ends it") {
    Scene scene(Limits{.voices = 1}, guarded("one.wav", "max_instances = 1\nfade_out = 1\n"));
    REQUIRE(scene.ok());
    scene.play("guard");
    const rkau_instance instance = scene.play("a");
    scene.run(512);
    CHECK(scene.state(instance) == is_virtual);
    CHECK(scene.play("a") == 0);
    CHECK(scene.last() == RKAU_ERROR_INSTANCE_LIMIT);
    // It makes no sound, so a fade out would only keep it.
    scene.stop(instance, RKAU_FADE_EVENT);
    CHECK(scene.state(instance) == stopping);
    scene.run(512);
    scene.update();
    CHECK(scene.state(instance) == ended);
    CHECK(scene.count(RKAU_NOTIFICATION_ENDED) == 1);
}

TEST_CASE("virtual voices: a stopping instance that loses its voice ends after 5 ms") {
    Scene scene(Limits{.voices = 1}, guarded("one.wav", "loop = true\n"));
    REQUIRE(scene.ok());
    const rkau_instance instance = scene.play("a");
    scene.run(512);
    scene.stop(instance, 10.0F);
    scene.update();
    scene.play("guard");
    scene.update();
    CHECK(scene.state(instance) == stopping);
    CHECK(scene.left(512)[0] > 0.9F);
    scene.update();
    CHECK(scene.state(instance) == ended);
    CHECK(rakit::test::peak(scene.left(512)) == 0.0F);
}

TEST_CASE("virtual voices: a play fails with POOL_FULL only when no instance is free") {
    Scene scene(Limits{.voices = 1, .instances = 3}, "[events.a]\nsounds = ['one.wav']\n");
    REQUIRE(scene.ok());
    for (int count = 0; count < 3; ++count) {
        scene.play("a");
        CHECK(scene.last() == RKAU_OK);
    }
    CHECK(scene.play("a") == 0);
    CHECK(scene.last() == RKAU_ERROR_POOL_FULL);
}

TEST_CASE("virtual voices: a stream always keeps a real voice") {
    Scene scene(Limits{.voices = 2, .streams = 4},
                "[events.music]\nsounds = ['stream.wav']\nload = 'stream'\npriority = 0\n"
                "volume_db = -90\n"
                "[events.a]\nsounds = ['one.wav']\npriority = 200\n");
    REQUIRE(scene.ok());
    const rkau_instance music = scene.play("music");
    const rkau_instance first = scene.play("a");
    const rkau_instance second = scene.play("a");
    scene.run(1024);
    CHECK(scene.state(music) == playing);
    CHECK(scene.state(first) == playing);
    CHECK(scene.state(second) == is_virtual);
    // The second stream takes the voice of the sound.
    const rkau_instance more_music = scene.play("music");
    REQUIRE(scene.last() == RKAU_OK);
    scene.run(1024);
    CHECK(scene.state(more_music) == playing);
    CHECK(scene.state(first) == is_virtual);
    // With no voice left for a stream, its play fails; a sound can play.
    CHECK(scene.play("music") == 0);
    CHECK(scene.last() == RKAU_ERROR_POOL_FULL);
    CHECK(scene.play("a") != 0);
    scene.stop(music);
    scene.run(1024);
    CHECK(scene.state(first) == playing);
    CHECK(scene.play("music") != 0);
}

TEST_CASE("virtual voices: the sounds on a paused bus are virtual and leave their voices") {
    Scene scene(Limits{.voices = 1},
                "[events.a]\nsounds = ['ramp.wav']\npriority = 200\nbus = 'game'\n"
                "[events.b]\nsounds = ['quarter.wav']\nloop = true\n",
                "[bus.game]\n");
    REQUIRE(scene.ok());
    const rkau_instance game = scene.play("a");
    const rkau_instance menu = scene.play("b");
    scene.run(512);
    CHECK(scene.state(game) == playing);
    CHECK(scene.state(menu) == is_virtual);
    scene.pause("game", true);
    scene.run(512);
    CHECK(scene.state(game) == is_virtual);
    CHECK(scene.state(menu) == playing);
    scene.run(48000);
    scene.pause("game", false);
    scene.run(512);
    CHECK(scene.state(game) == playing);
    CHECK(scene.state(menu) == is_virtual);
    // It played 512 frames, 240 in the fade of the pause, and 512 now.
    CHECK(scene.left(1)[0] == rakit::test::ramp_at(512 + 240 + 512));
}

TEST_CASE("virtual voices: a sound on a paused bus gives its decoder to another one") {
    for (const std::string_view sound : {"tone.ogg", "tone.pcm"}) {
        const std::string keys = std::string("sounds = ['").append(sound).append("']\n");
        const std::string events = std::string("[events.game]\n")
                                       .append(keys)
                                       .append("loop = true\nbus = 'game'\n[events.menu]\n")
                                       .append(keys)
                                       .append("loop = true\n");
        Scene scene(Limits{.voices = 2, .decoders = 1}, events, "[bus.game]\n");
        REQUIRE(scene.ok());
        scene.play("game");
        scene.run(1024);
        scene.pause("game", true);
        scene.run(1024);
        CHECK(rakit::test::peak(scene.render(512)) == 0.0F);
        scene.play("menu");
        scene.run(1024);
        CHECK(rakit::test::peak(scene.render(512)) > 0.1F);
    }
}

namespace {

// The sound on the bus "game" plays alone, is paused, and plays on.
std::vector<float> play_with_pause(const Scene& scene) {
    scene.run(5000);
    scene.pause("game", true);
    scene.run(2048);
    scene.pause("game", false);
    scene.update();
    return scene.render(2048);
}

} // namespace

TEST_CASE("virtual voices: a resumed sound plays on where it was") {
    for (const std::string_view sound :
         {"loop.ogg", "tone.ogg", "ima_loop.wav", "ramp.wav", "tone.pcm"}) {
        const std::string keys = std::string("sounds = ['")
                                     .append(sound)
                                     .append("']\nloop = true\npitch_semitones = 3\n"
                                             "params.x = {range = [0, 1]}\n"
                                             "curves = [{param = 'x', target = 'low_pass_hz', "
                                             "points = [[0, 200]]}]\n");
        Scene scene(Limits{.voices = 1}, "[events.a]\nbus = 'game'\n" + keys, "[bus.game]\n");
        Scene reference(Limits{.voices = 1}, "[events.a]\n" + keys);
        REQUIRE(scene.ok());
        REQUIRE(reference.ok());
        scene.play("a");
        reference.play("a");
        const std::vector<float> actual = play_with_pause(scene);
        // The 5 ms fade out of the pause plays 240 frames.
        reference.run(5000);
        reference.update();
        static_cast<void>(reference.render(ramp_frames));
        const std::vector<float> wanted = reference.render(2048);
        CHECK(rakit::test::peak(wanted) > 0.0F);
        CHECK(rakit::test::max_difference(std::span(actual).subspan(2 * ramp_frames),
                                          std::span(wanted).subspan(2 * ramp_frames)) == 0.0F);
    }
}

TEST_CASE("virtual voices: a resumed Vorbis sound does not start its file again") {
    // Also when the mixer ends the fade out after the last update of the
    // pause.
    for (const std::size_t pause_frames : {std::size_t{512}, std::size_t{4096}}) {
        const std::string keys = "sounds = ['loop.ogg']\nloop = true\n";
        Scene scene(Limits{.voices = 1}, "[events.a]\nbus = 'game'\n" + keys, "[bus.game]\n");
        Scene reference(Limits{.voices = 1}, "[events.a]\n" + keys);
        REQUIRE(scene.ok());
        REQUIRE(reference.ok());
        scene.play("a");
        scene.run(5120);
        scene.pause("game", true);
        scene.run(pause_frames);
        scene.damage_loop_start();
        scene.pause("game", false);
        scene.update();
        const std::vector<float> actual = scene.render(1024);
        reference.play("a");
        reference.run(5120);
        static_cast<void>(reference.render(ramp_frames));
        const std::vector<float> wanted = reference.render(1024);
        CHECK(rakit::test::max_difference(std::span(actual).subspan(2 * ramp_frames),
                                          std::span(wanted).subspan(2 * ramp_frames)) == 0.0F);
    }
}

TEST_CASE("virtual voices: a filter that changes in a pause has its new value at the resume") {
    Scene scene(
        Limits{.voices = 1},
        "[events.a]\nsounds = ['tone.ogg']\nloop = true\nbus = 'game'\n"
        "params.x = {range = [0, 1]}\n"
        "curves = [{param = 'x', target = 'low_pass_hz', points = [[0, 20000], [1, 50]]}]\n",
        "[bus.game]\n");
    REQUIRE(scene.ok());
    const rkau_instance instance = scene.play("a");
    scene.run(5120);
    const float open = rakit::test::peak(scene.render(2048));
    scene.pause("game", true);
    scene.run(1024);
    scene.set_param(instance, "x", 1.0F);
    scene.run(1024);
    scene.pause("game", false);
    scene.update();
    const float muffled = rakit::test::peak(scene.render(2048));
    CHECK(muffled > 0.0F);
    CHECK(muffled < open / 10.0F);
}

TEST_CASE("virtual voices: a sound that gave its decoder away in a pause finds its place again") {
    Scene scene(Limits{.voices = 2, .decoders = 1},
                "[events.a]\nsounds = ['loop.ogg']\nloop = true\nbus = 'game'\n"
                "[events.menu]\nsounds = ['tone.ogg']\nloop = true\n",
                "[bus.game]\n");
    Scene reference(Limits{.voices = 1}, "[events.a]\nsounds = ['loop.ogg']\nloop = true\n");
    REQUIRE(scene.ok());
    REQUIRE(reference.ok());
    const rkau_instance instance = scene.play("a");
    scene.run(5000);
    scene.pause("game", true);
    scene.run(1024);
    const rkau_instance menu = scene.play("menu");
    scene.run(1024);
    CHECK(rakit::test::peak(scene.render(512)) > 0.1F);
    scene.stop(menu);
    scene.run(1024);
    scene.pause("game", false);
    scene.update();
    CHECK(scene.state(instance) == playing);
    const std::vector<float> actual = scene.render(1024);
    reference.play("a");
    reference.run(5000);
    static_cast<void>(reference.render(ramp_frames));
    const std::vector<float> wanted = reference.render(1024);
    CHECK(rakit::test::max_difference(std::span(actual).subspan(2 * ramp_frames),
                                      std::span(wanted).subspan(2 * ramp_frames)) == 0.0F);
}

TEST_CASE("virtual voices: a sound that gets no voice after a pause gives its decoder back") {
    Scene scene(Limits{.voices = 1, .decoders = 1},
                "[events.a]\nsounds = ['tone.ogg']\nloop = true\nbus = 'game'\n"
                "[events.guard]\nsounds = ['silence.wav']\nloop = true\npriority = 150\n"
                "[events.high]\nsounds = ['tone.ogg']\nloop = true\npriority = 200\n",
                "[bus.game]\n");
    REQUIRE(scene.ok());
    const rkau_instance first = scene.play("a");
    scene.run(1024);
    scene.pause("game", true);
    scene.run(1024);
    scene.play("guard");
    scene.run(1024);
    scene.pause("game", false);
    scene.run(1024);
    CHECK(scene.state(first) == is_virtual);
    scene.play("high");
    scene.run(1024);
    CHECK(rakit::test::peak(scene.render(512)) > 0.1F);
}

TEST_CASE("virtual voices: a sound played in a pause starts at its first frame") {
    // The decoder is still in use when the bus resumes.
    Scene scene(Limits{.voices = 4, .decoders = 1},
                "[events.low]\nsounds = ['tone.ogg']\nloop = true\nvolume_db = -60\n"
                "[events.game]\nsounds = ['loop.ogg']\nloop = true\nbus = 'game'\n"
                "priority = 200\n",
                "[bus.game]\n");
    Scene reference(Limits{.voices = 1}, "[events.game]\nsounds = ['loop.ogg']\nloop = true\n");
    REQUIRE(scene.ok());
    REQUIRE(reference.ok());
    const rkau_instance low = scene.play("low");
    scene.run(1024);
    scene.pause("game", true);
    scene.run(1024);
    const rkau_instance game = scene.play("game");
    scene.run(1024);
    CHECK(scene.state(game) == is_virtual);
    CHECK(scene.state(low) == playing);
    scene.pause("game", false);
    // The decoder changes its owner.
    scene.run(512);
    scene.update();
    CHECK(scene.state(game) == playing);
    const std::vector<float> actual = scene.render(1024);
    reference.play("game");
    reference.update();
    CHECK(rakit::test::max_difference(actual, reference.render(1024)) < 1e-6F);
}

TEST_CASE("virtual voices: the decoders limit the real voices of compressed Vorbis sounds") {
    Scene scene(Limits{.voices = 4, .decoders = 1},
                "[events.a]\nsounds = ['tone.ogg']\nloop = true\n"
                "[events.b]\nsounds = ['tone.ogg']\nloop = true\npriority = 200\n"
                "[events.c]\nsounds = ['quarter.wav']\npriority = 0\n");
    REQUIRE(scene.ok());
    const rkau_instance first = scene.play("a");
    const rkau_instance wave = scene.play("c");
    scene.run(512);
    CHECK(scene.state(first) == playing);
    CHECK(scene.state(wave) == playing);
    // The new sound waits for the decoder of the old one, then starts at its
    // first frame.
    const rkau_instance second = scene.play("b");
    REQUIRE(scene.last() == RKAU_OK);
    scene.run(512);
    CHECK(scene.state(first) == is_virtual);
    CHECK(scene.state(second) == playing);
    scene.update();
    scene.stop(wave);
    scene.update();
    const std::vector<float> actual = scene.render(1000);
    const Limits defaults;
    Scene alone(defaults, "[events.b]\nsounds = ['tone.ogg']\nloop = true\n");
    REQUIRE(alone.ok());
    alone.play("b");
    alone.update();
    CHECK(rakit::test::max_difference(actual, alone.render(1000)) == 0.0F);
    scene.stop(second);
    scene.run(1024);
    scene.run(1024);
    CHECK(scene.state(first) == playing);
}

TEST_CASE("virtual voices: a start that waits for the command queue keeps no decoder") {
    Scene scene(Limits{.voices = 3, .decoders = 1, .commands = 1},
                "[events.silence]\nsounds = ['silence.wav']\nloop = true\n"
                "[events.low]\nsounds = ['tone.ogg']\nloop = true\n"
                "[events.high]\nsounds = ['tone.ogg']\nloop = true\npriority = 200\n");
    REQUIRE(scene.ok());
    // The start of the silence fills the queue, so "low" waits.
    scene.play("silence");
    const rkau_instance low = scene.play("low");
    scene.run(512);
    // Now the only decoder is for "high".
    const rkau_instance high = scene.play("high");
    scene.run(2048);
    CHECK(scene.state(low) == is_virtual);
    CHECK(scene.state(high) == playing);
    CHECK(rakit::test::peak(scene.render(512)) > 0.1F);
}

TEST_CASE("virtual voices: a return that waits for the command queue keeps no decoder") {
    Scene scene(Limits{.voices = 3, .decoders = 1, .commands = 1},
                "[events.silence]\nsounds = ['silence.wav']\nloop = true\n"
                "[events.low]\nsounds = ['tone.ogg']\nloop = true\n"
                "[events.high]\nsounds = ['tone.ogg']\nloop = true\npriority = 200\n");
    REQUIRE(scene.ok());
    const rkau_instance first = scene.play("high");
    const rkau_instance low = scene.play("low");
    scene.run(2048);
    CHECK(scene.state(low) == is_virtual);
    scene.stop(first);
    scene.play("silence");
    scene.run(512);
    // The decoder is free now, but the start of the silence fills the queue,
    // so "low" waits to come back.
    scene.run(512);
    CHECK(scene.state(first) == ended);
    CHECK(scene.state(low) == is_virtual);
    // Now the only decoder is for a new "high".
    scene.play("high");
    scene.run(2048);
    CHECK(rakit::test::peak(scene.render(512)) > 0.1F);
}

TEST_CASE("virtual voices: a sound that fades out keeps its decoder when the queue is full") {
    Scene scene(Limits{.voices = 2, .decoders = 1, .commands = 1},
                "[events.low]\nsounds = ['tone.ogg']\nloop = true\n"
                "[events.high]\nsounds = ['tone.ogg']\nloop = true\npriority = 200\n");
    REQUIRE(scene.ok());
    scene.play("low");
    scene.run(2048);
    const rkau_instance first = scene.play("high");
    // The command that takes the voice of "low" fills the queue. Then "low"
    // is to come back, and the command for that finds no room.
    scene.update();
    scene.stop(first);
    scene.update();
    const rkau_instance second = scene.play("high");
    scene.update();
    static_cast<void>(scene.render(64));
    // "low" still fades out, so the new sound must wait for the decoder.
    scene.update();
    const std::vector<float> left = scene.left(512);
    CHECK(rakit::test::peak(std::span(left).first(150)) > 0.01F);
    CHECK(rakit::test::peak(std::span(left).subspan(176)) == 0.0F);
    scene.run(512);
    CHECK(rakit::test::peak(scene.render(512)) > 0.1F);
    CHECK(scene.state(second) == playing);
}

TEST_CASE("virtual voices: a sound that fades out for a stop ends below -80 dB") {
    Scene scene(Limits{.voices = 2}, "[events.a]\nsounds = ['one.wav']\nvolume_db = -70\n");
    REQUIRE(scene.ok());
    const rkau_instance instance = scene.play("a");
    scene.run(512);
    // A straight line from -70 dB is at -80 dB after 68% of its time.
    scene.stop(instance, 0.5F);
    scene.run(14400);
    CHECK(scene.state(instance) == stopping);
    scene.run(4800);
    CHECK(scene.state(instance) == ended);
}

TEST_CASE("virtual voices: many instances share few voices with a small command queue") {
    Scene scene(Limits{.voices = 4, .instances = 64, .decoders = 2, .commands = 2},
                "[events.a]\nsounds = ['loop.ogg', 'ima_loop.wav', 'ramp.wav']\n"
                "pick = 'sequence'\nloop = true\nspatial = {max_distance = 100}\n");
    REQUIRE(scene.ok());
    std::vector<rkau_instance> instances;
    for (int index = 0; index < 64; ++index) {
        instances.push_back(scene.play("a"));
        REQUIRE(scene.last() == RKAU_OK);
    }
    // The sounds stand in a line, and the player walks along it.
    for (int step = 0; step < 400; ++step) {
        for (std::size_t index = 0; index < instances.size(); ++index) {
            scene.place(instances[index],
                        static_cast<float>(index) - (static_cast<float>(step) / 5.0F));
        }
        scene.run(256);
    }
    // At rest, the commands catch up.
    scene.run(std::size_t{512} * 200);
    const auto real = std::ranges::count_if(
        instances, [&](rkau_instance instance) { return scene.state(instance) == playing; });
    CHECK(real == 4);
    for (const rkau_instance instance : instances) {
        scene.stop(instance);
    }
    scene.run(std::size_t{512} * 100);
    CHECK(scene.count(RKAU_NOTIFICATION_ENDED) == 64);
    CHECK(rakit::test::peak(scene.render(512)) == 0.0F);
}
