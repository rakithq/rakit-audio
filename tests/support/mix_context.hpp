// The helpers of the tests of the mix through the C API: a context with test
// sounds, and the values that these sounds have.
#pragma once

#include "rakit_audio.h"
#include "test_host.hpp"
#include "tone_measure.hpp"
#include "wav_bytes.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <string>
#include <string_view>
#include <vector>

namespace rakit::test {

constexpr double mix_sample_rate = 48000.0;
// The bus ramps: 5 ms at 48 kHz.
constexpr std::size_t bus_ramp_frames = 240;

// The value of frame `frame` of a sine of `frequency` Hz and `amplitude`, as
// a float WAV file stores it.
inline float sine_at(double frequency, double amplitude, std::size_t frame) {
    return static_cast<float>(amplitude * std::sin(2.0 * std::numbers::pi * frequency *
                                                   static_cast<double>(frame) / mix_sample_rate));
}

// A float mono WAV file of a sine.
inline std::string tone_wav(double frequency, double amplitude, std::size_t frames) {
    return make_wav(WavSpec{.encoding = WavEncoding::float32},
                    sine(frames, 1, frequency, amplitude));
}

// The value of frame `frame` of ramp.wav: it tells the play position.
inline float ramp_at(std::size_t frame) {
    return static_cast<float>(static_cast<double>(frame + 1) * 1e-5);
}

// A float mono WAV file whose frame i has the value (i + 1) / 100000.
inline std::string ramp_wav(std::size_t frames) {
    std::vector<double> samples(frames);
    for (std::size_t frame = 0; frame < frames; ++frame) {
        samples[frame] = static_cast<double>(ramp_at(frame));
    }
    return make_wav(WavSpec{.encoding = WavEncoding::float32}, samples);
}

// A context of a test host with the sound files tone.wav (1 kHz, 0.5, one
// second), high.wav (4 kHz, 0.5, one second) and ramp.wav (one second).
class MixContext {
  public:
    explicit MixContext(std::uint32_t channels = 2, std::uint32_t max_commands = 0)
        : channel_count(channels) {
        host.files.add("tone.wav", tone_wav(1000.0, 0.5, 48000));
        host.files.add("high.wav", tone_wav(4000.0, 0.5, 48000));
        host.files.add("ramp.wav", ramp_wav(48000));
        rkau_context_desc desc = host.context_desc();
        desc.channel_count = channels;
        desc.max_commands = max_commands;
        rkau_context_create(&desc, &context);
    }
    ~MixContext() { rkau_context_destroy(context); }
    MixContext(const MixContext&) = delete;
    MixContext& operator=(const MixContext&) = delete;
    MixContext(MixContext&&) = delete;
    MixContext& operator=(MixContext&&) = delete;

    [[nodiscard]] rkau_context* get() const noexcept { return context; }

    rkau_result load_mix(std::string_view toml, const std::string& path = "mix.toml") {
        host.files.add(path, std::string(toml));
        return rkau_mix_load(context, path.data(), path.size());
    }

    rkau_result load_events(std::string_view toml, const std::string& path = "events.toml") {
        host.files.add(path, std::string(toml));
        return rkau_event_file_load(context, path.data(), path.size());
    }

    [[nodiscard]] rkau_bus_id bus(std::string_view name) const {
        rkau_bus_id bus = 0;
        rkau_bus_find(context, name.data(), name.size(), &bus);
        return bus;
    }

    [[nodiscard]] rkau_instance play(std::string_view name) const {
        rkau_event_id event = 0;
        rkau_instance instance = 0;
        if (rkau_event_find(context, name.data(), name.size(), &event) == RKAU_OK) {
            rkau_event_play(context, event, &instance);
        }
        return instance;
    }

    void update(float seconds = 0.0F) const { rkau_context_update(context, seconds); }

    // Renders `frames` frames and gives all channels, interleaved.
    [[nodiscard]] std::vector<float> render(std::size_t frames) const {
        std::vector<float> samples(frames * channel_count, 99.0F);
        rkau_context_render(context, samples.data(), static_cast<std::uint32_t>(frames));
        return samples;
    }

    // Renders `frames` frames that the test does not look at.
    void skip(std::size_t frames) const { static_cast<void>(render(frames)); }

    // Renders `frames` frames and gives the left channel.
    [[nodiscard]] std::vector<float> render_left(std::size_t frames) const {
        const std::vector<float> all = render(frames);
        std::vector<float> left;
        left.reserve(frames);
        for (std::size_t sample = 0; sample < all.size(); sample += channel_count) {
            left.push_back(all[sample]);
        }
        return left;
    }

    TestHost host;
    rkau_context* context = nullptr;
    std::uint32_t channel_count = 2;
};

// The amplitude of the `frequency` part of `samples`, which start at frame
// `first` and have a whole number of periods.
inline double amplitude_at(const std::vector<float>& samples, double frequency, std::size_t first) {
    return amplitude_of(samples, frequency, first, mix_sample_rate);
}

// The largest difference of two samples in a row.
inline float largest_step(const std::vector<float>& samples) {
    float step = 0.0F;
    for (std::size_t index = 1; index < samples.size(); ++index) {
        step = std::max(step, std::abs(samples[index] - samples[index - 1]));
    }
    return step;
}

// The number of samples that differ by more than `tolerance`, and of samples
// that only one side has.
inline std::size_t count_differences(const std::vector<float>& actual,
                                     const std::vector<float>& expected, float tolerance) {
    std::size_t differences = 0;
    for (std::size_t index = 0; index < actual.size() && index < expected.size(); ++index) {
        if (std::abs(actual[index] - expected[index]) > tolerance) {
            ++differences;
        }
    }
    return differences + (actual.size() > expected.size() ? actual.size() - expected.size()
                                                          : expected.size() - actual.size());
}

} // namespace rakit::test
