// A scene for tests through the C API: a context with small pools, test
// sounds of each kind, and a list of the notifications.
#pragma once

#include "byte_decoder.hpp"
#include "example_plugins.h"
#include "golden_audio.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "test_host.hpp"
#include "wav_bytes.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <string>
#include <string_view>
#include <vector>

namespace rakit::test {

// A float mono WAV file of `frames` frames of `value`.
inline std::string flat_wav(std::size_t frames, double value) {
    return rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32},
                                 std::vector<double>(frames, value));
}

// A float mono WAV file of one second of a 40 Hz sine at 0.9.
inline std::string bass_wav() {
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
        host_.streams.add("loop.ogg", rakit::test::golden_bytes("input_vorbis_loop_stereo.ogg"));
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

    void pause(rkau_instance instance, bool paused) const {
        rkau_instance_set_paused(context_, instance, paused ? 1 : 0);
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

} // namespace rakit::test
