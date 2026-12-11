// The benchmark that chose the resampler (docs/benchmarks.md, "Resampler
// choice"). It compares three ways to read a sound between its frames:
// linear interpolation, the 4-point Hermite curve of the library, and an
// 8-tap windowed sinc (Lanczos, a = 4, with a table of 1024 fraction steps). For each one it prints
// one JSON line with the time for each output frame of 64 voices and the signal to error ratio of
// two sine tones, played from 44,100 Hz at 48,000 Hz.
//
//     rakit_audio_resampler_choice

#include "core/resampler.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <numbers>
#include <string_view>
#include <vector>

namespace {

using rakit::audio::position_fraction_bits;
using rakit::audio::position_fraction_mask;
using rakit::audio::SoundFrames;

constexpr double file_rate = 44100.0;
constexpr double output_rate = 48000.0;

// A frame of a mono sound, with silence outside it.
float frame_at(const SoundFrames& sound, std::int64_t index) {
    if (index < 0 || index >= static_cast<std::int64_t>(sound.frame_count)) {
        return 0.0F;
    }
    return sound.samples[index];
}

float fraction_of(std::uint64_t position) {
    return static_cast<float>(position & position_fraction_mask) * (1.0F / 4294967296.0F);
}

float linear(const SoundFrames& sound, std::uint64_t position) {
    const auto index = static_cast<std::int64_t>(position >> position_fraction_bits);
    const float now = frame_at(sound, index);
    return now + ((frame_at(sound, index + 1) - now) * fraction_of(position));
}

float hermite(const SoundFrames& sound, std::uint64_t position) {
    return rakit::audio::resample(sound, position, false).left;
}

constexpr int half_taps = 4;
constexpr int taps = 2 * half_taps;
// The fraction steps of the weight table.
constexpr int phases = 1024;

// The Lanczos window with a = 4 times sinc, at `distance` frames.
float lanczos(float distance) {
    if (distance == 0.0F) {
        return 1.0F;
    }
    const float angle = std::numbers::pi_v<float> * distance;
    return half_taps * std::sin(angle) * std::sin(angle / half_taps) / (angle * angle);
}

// The weights of the 8 taps for each of `phases` fractions, as a fast mixer
// would keep them.
const std::vector<float>& sinc_table() {
    static const std::vector<float> table = [] {
        std::vector<float> weights(static_cast<std::size_t>(phases) * taps);
        for (int phase = 0; phase < phases; ++phase) {
            const float fraction = static_cast<float>(phase) / phases;
            for (int tap = 0; tap < taps; ++tap) {
                weights[static_cast<std::size_t>((phase * taps) + tap)] =
                    lanczos(static_cast<float>(tap - half_taps + 1) - fraction);
            }
        }
        return weights;
    }();
    return table;
}

// The 8 frames around the position with the table weights of the nearest
// fraction step.
float sinc8(const SoundFrames& sound, std::uint64_t position) {
    const auto index = static_cast<std::int64_t>(position >> position_fraction_bits);
    const auto phase = static_cast<std::size_t>((position & position_fraction_mask) >> 22U);
    const float* weights = sinc_table().data() + (phase * taps);
    float sum = 0.0F;
    for (int tap = 0; tap < taps; ++tap) {
        sum += weights[tap] * frame_at(sound, index + tap - half_taps + 1);
    }
    return sum;
}

using Reader = float (*)(const SoundFrames&, std::uint64_t);

std::uint64_t step_of(double semitones) {
    return static_cast<std::uint64_t>(
        std::floor(std::ldexp(file_rate / output_rate * std::exp2(semitones / 12.0), 32)));
}

// The signal to error ratio in dB of a sine tone at `frequency`, read at
// the output rate, against the exact sine at the same times. The first and
// last 16 frames are left out (the edges of the sound).
double signal_to_error(Reader reader, double frequency) {
    constexpr std::size_t frames = 44100;
    std::vector<float> samples(frames);
    for (std::size_t frame = 0; frame < frames; ++frame) {
        samples[frame] = static_cast<float>(
            std::sin(2.0 * std::numbers::pi * frequency * static_cast<double>(frame) / file_rate));
    }
    const SoundFrames sound{.samples = samples.data(), .frame_count = frames, .channel_count = 1};
    const std::uint64_t step = step_of(0.0);
    double signal = 0.0;
    double error = 0.0;
    for (std::uint64_t position = std::uint64_t{16} << 32U;
         (position >> position_fraction_bits) < frames - 16; position += step) {
        const double time = std::ldexp(static_cast<double>(position), -32) / file_rate;
        const double exact = std::sin(2.0 * std::numbers::pi * frequency * time);
        const double difference = static_cast<double>(reader(sound, position)) - exact;
        signal += exact * exact;
        error += difference * difference;
    }
    return 10.0 * std::log10(signal / error);
}

// The median time in nanoseconds for each output frame of one voice: 64
// voices of 512 frames, 200 times, pitched up 3 semitones.
double time_per_frame(Reader reader, float& sink) {
    constexpr std::size_t frames = 48000;
    constexpr int voices = 64;
    constexpr int block = 512;
    std::vector<float> samples(frames);
    for (std::size_t frame = 0; frame < frames; ++frame) {
        samples[frame] = static_cast<float>(std::sin(static_cast<double>(frame) * 0.05));
    }
    const SoundFrames sound{.samples = samples.data(), .frame_count = frames, .channel_count = 1};
    const std::uint64_t step = step_of(3.0);
    std::vector<double> times;
    std::array<std::uint64_t, voices> positions{};
    for (int voice = 0; voice < voices; ++voice) {
        positions[static_cast<std::size_t>(voice)] =
            std::uint64_t{static_cast<unsigned>(voice) * 100U} << 32U;
    }
    std::array<float, block> out{};
    for (int sample = 0; sample < 200; ++sample) {
        const auto start = std::chrono::steady_clock::now();
        for (std::uint64_t& position : positions) {
            for (float& value : out) {
                value += reader(sound, position);
                position += step;
                if ((position >> position_fraction_bits) >= frames - 8) {
                    position = 0;
                }
            }
        }
        const auto end = std::chrono::steady_clock::now();
        times.push_back(std::chrono::duration<double, std::nano>(end - start).count() /
                        (voices * block));
    }
    sink += out[0];
    std::ranges::sort(times);
    return times[times.size() / 2];
}

} // namespace

int main() {
    struct Candidate {
        std::string_view name;
        Reader reader;
    };
    const std::array<Candidate, 3> candidates = {
        Candidate{.name = "linear", .reader = &linear},
        Candidate{.name = "hermite4", .reader = &hermite},
        Candidate{.name = "sinc8", .reader = &sinc8},
    };
    float sink = 0.0F;
    for (const Candidate& candidate : candidates) {
        const double nanoseconds = time_per_frame(candidate.reader, sink);
        std::printf("{\"resampler\":\"%.*s\",\"ns_per_voice_frame\":%.2f,"
                    "\"snr_1khz_db\":%.1f,\"snr_5khz_db\":%.1f,\"snr_10khz_db\":%.1f}\n",
                    static_cast<int>(candidate.name.size()), candidate.name.data(), nanoseconds,
                    signal_to_error(candidate.reader, 1000.0),
                    signal_to_error(candidate.reader, 5000.0),
                    signal_to_error(candidate.reader, 10000.0));
    }
    // Uses the output, so that the compiler keeps the work.
    return sink == 12345.0F ? 1 : 0;
}
