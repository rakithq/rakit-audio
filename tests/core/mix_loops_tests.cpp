// Tests of the mixer loops: each version with SIMD instructions that this
// build and this processor have must give the sound of the plain version.
#include "rkau_build_options.h"

#include "core/filter_math.hpp"
#include "core/mix_loops.hpp"
#include "rakit_test.hpp"
#include "simd/cpu.hpp"
#include "simd/target.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

using rakit::audio::best_mix_loops;
using rakit::audio::FilterKind;
using rakit::audio::find_mix_loops;
using rakit::audio::FixedFilter;
using rakit::audio::MixLoops;
using rakit::audio::plain_mix_loops;
using rakit::audio::Ramp;
using rakit::simd::InstructionSet;
using rakit::simd::vector_instructions;

namespace {

// The tolerance of the golden WAV files.
constexpr float tolerance = 0.00001F;
// Counts around the sizes of the vectors and of the blocks of the filter, and
// the size of a block of the mixer.
constexpr std::array<std::uint32_t, 21> counts = {
    0, 1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 23, 31, 32, 33, 39, 40, 63, 255, 256,
};
// What the loops must not change after the last sample.
constexpr float guard = 7.0F;
constexpr std::size_t guard_count = 16;

std::vector<const MixLoops*> simd_versions() {
    std::vector<const MixLoops*> versions;
    for (const InstructionSet instructions : vector_instructions) {
        if (const MixLoops* loops = find_mix_loops(instructions)) {
            versions.push_back(loops);
        }
    }
    return versions;
}

// `count` samples of noise from -1 to 1, the same ones in each run.
std::vector<float> noise(std::size_t count, std::uint32_t seed = 1) {
    std::vector<float> samples(count);
    std::uint32_t state = seed;
    for (float& sample : samples) {
        state = (state * 1664525U) + 1013904223U;
        sample = (static_cast<float>(state >> 8U) / 8388608.0F) - 1.0F;
    }
    return samples;
}

// `count` samples to write over or to add to, then the guard.
std::vector<float> with_guard(std::vector<float> samples) {
    samples.insert(samples.end(), guard_count, guard);
    return samples;
}

// True when the samples are almost the same, and the ones after the first
// `count` are exactly the same.
bool almost_equal(std::span<const float> samples, std::span<const float> expected,
                  std::size_t count) {
    for (std::size_t index = 0; index < expected.size(); ++index) {
        const float difference = std::abs(samples[index] - expected[index]);
        // The negation also finds a NaN.
        if (!(difference <= (index < count ? tolerance : 0.0F))) {
            return false;
        }
    }
    return true;
}

FixedFilter filter_at(double cutoff, FilterKind kind) {
    // The coefficients of docs/adr/0010-bus-graph-filters-and-limiter.md at
    // 48 kHz.
    const double damping = std::numbers::sqrt2;
    const double prewarp = std::tan(std::numbers::pi * cutoff / 48000.0);
    const double first = 1.0 / (1.0 + (prewarp * (prewarp + damping)));
    return FixedFilter{
        .coefficients = {.a1 = first, .a2 = prewarp * first, .a3 = prewarp * prewarp * first},
        .damping = damping,
        .kind = kind,
    };
}

} // namespace

TEST_CASE("mix loops: a processor with SIMD instructions uses them") {
#if RKAU_SIMD && (defined(RAKIT_SIMD_X64) || defined(RAKIT_SIMD_ARM64))
    CHECK(!simd_versions().empty());
    CHECK(best_mix_loops().instructions == simd_versions().front()->instructions);
#else
    CHECK(simd_versions().empty());
    CHECK(best_mix_loops().instructions == InstructionSet::plain);
#endif
    CHECK(find_mix_loops(InstructionSet::plain) == &plain_mix_loops());
    for (const MixLoops* loops : simd_versions()) {
        CHECK(find_mix_loops(loops->instructions) == loops);
    }
}

#if defined(RAKIT_SIMD_X64) && defined(__GNUC__)
TEST_CASE("mix loops: the check of the processor agrees with the one of the compiler") {
    const bool expected = __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma");
    CHECK(rakit::simd::has_avx2() == expected);
}
#endif

TEST_CASE("mix loops: the resampler gives the sound of the plain loop") {
    constexpr std::uint64_t one = std::uint64_t{1} << 32U;
    // No pitch, 44.1 kHz at 48 kHz, up and down, the least step, and 4 octaves
    // up.
    constexpr std::array<std::uint64_t, 7> steps = {
        one, 3946001203U, one / 2, (one * 3) / 2, 1, (one * 7) + 12345, one * 16,
    };
    constexpr std::array<std::uint64_t, 5> positions = {0, 1, one / 2, one - 1, (one * 3) + 77};
    for (const MixLoops* loops : simd_versions()) {
        for (const std::uint64_t step : steps) {
            for (const std::uint64_t position : positions) {
                for (const std::uint32_t count : counts) {
                    // Exactly the samples that the curve reads, so that the
                    // address sanitizer finds a read of more.
                    const std::uint64_t last = position + (step * (count > 0 ? count - 1 : 0));
                    const std::vector<float> sound = noise((last >> 32U) + 4);
                    std::vector<float> expected = with_guard(std::vector<float>(count));
                    std::vector<float> samples = expected;
                    plain_mix_loops().resample(sound.data(), position, step, 0.75F, expected.data(),
                                               count);
                    loops->resample(sound.data(), position, step, 0.75F, samples.data(), count);
                    CHECK(almost_equal(samples, expected, count));
                }
            }
        }
    }
}

TEST_CASE("mix loops: the filter gives the sound of the plain loop") {
    for (const MixLoops* loops : simd_versions()) {
        for (const double cutoff : {10.0, 100.0, 1000.0, 8000.0, 22000.0}) {
            for (const FilterKind kind : {FilterKind::low_pass, FilterKind::high_pass}) {
                const FixedFilter filter = filter_at(cutoff, kind);
                for (const std::uint32_t count : counts) {
                    std::vector<float> expected = with_guard(noise(count));
                    std::vector<float> samples = expected;
                    std::array<double, 2> expected_state = {0.25, -0.5};
                    std::array<double, 2> state = expected_state;
                    plain_mix_loops().filter(filter, expected_state.data(), expected.data(), count);
                    loops->filter(filter, state.data(), samples.data(), count);
                    CHECK(almost_equal(samples, expected, count));
                    CHECK(std::abs(state[0] - expected_state[0]) < 1e-9);
                    CHECK(std::abs(state[1] - expected_state[1]) < 1e-9);
                }
            }
        }
    }
}

TEST_CASE("mix loops: the filter stays with the plain loop for 10 seconds") {
    constexpr std::uint32_t block = 256;
    for (const MixLoops* loops : simd_versions()) {
        for (const double cutoff : {10.0, 500.0, 22000.0}) {
            for (const FilterKind kind : {FilterKind::low_pass, FilterKind::high_pass}) {
                const FixedFilter filter = filter_at(cutoff, kind);
                std::array<double, 2> expected_state{};
                std::array<double, 2> state{};
                bool same = true;
                for (std::uint32_t part = 0; part < 480000 / block; ++part) {
                    std::vector<float> expected = noise(block, part + 1);
                    std::vector<float> samples = expected;
                    plain_mix_loops().filter(filter, expected_state.data(), expected.data(), block);
                    loops->filter(filter, state.data(), samples.data(), block);
                    same = same && almost_equal(samples, expected, block);
                }
                CHECK(same);
            }
        }
    }
}

TEST_CASE("mix loops: a ramp gives the values of the plain loop") {
    for (const MixLoops* loops : simd_versions()) {
        for (const std::uint32_t count : counts) {
            // A ramp that ends at the last sample, and one that goes on.
            for (const std::uint32_t more : {0U, 1U, 100U}) {
                const Ramp ramp{.start = 0.25F, .end = 1.5F, .left = count + more, .length = 480};
                std::vector<float> expected = with_guard(noise(count));
                std::vector<float> samples = expected;
                plain_mix_loops().ramp(ramp, expected.data(), count);
                loops->ramp(ramp, samples.data(), count);
                CHECK(almost_equal(samples, expected, count));
            }
        }
    }
}

TEST_CASE("mix loops: the last frame of a ramp has its end value") {
    std::vector<const MixLoops*> versions = simd_versions();
    versions.push_back(&plain_mix_loops());
    for (const MixLoops* loops : versions) {
        std::vector<float> samples(240, 1.0F);
        const Ramp ramp{.start = 1.0F, .end = 0.0F, .left = 240, .length = 240};
        loops->ramp(ramp, samples.data(), 240);
        CHECK(samples.back() == 0.0F);
        CHECK(std::abs(samples.front() - (239.0F / 240.0F)) <= tolerance);
    }
}

namespace {

// Runs `pan` with `loops` and with the plain loops, each on its own copy of
// the same `channels` channels of noise, and compares the two.
template <typename Pan>
bool pans_almost_equal(const MixLoops& loops, std::uint32_t count, std::size_t channels,
                       const Pan& pan) {
    const std::size_t size = count * channels;
    std::vector<float> expected = with_guard(noise(size, 2));
    std::vector<float> out(expected);
    pan(plain_mix_loops(), expected.data());
    pan(loops, out.data());
    return almost_equal(out, expected, size);
}

} // namespace

TEST_CASE("mix loops: the pans give the sound of the plain loop") {
    constexpr std::array<float, 8> shares = {0.5F, -0.25F, 1.0F, 0.0F, 0.125F, 0.75F, 0.3F, 0.9F};
    for (const MixLoops* loops : simd_versions()) {
        for (const std::uint32_t count : counts) {
            const std::vector<float> samples = noise(count);
            CHECK(pans_almost_equal(*loops, count, 2, [&](const MixLoops& version, float* out) {
                version.pan_stereo(samples.data(), shares.data(), out, count);
            }));
            CHECK(pans_almost_equal(*loops, count, 8, [&](const MixLoops& version, float* out) {
                version.pan_7_1(samples.data(), shares.data(), out, count);
            }));
            const std::array<Ramp, 2> ramps = {
                Ramp{.start = 0.0F, .end = 1.0F, .left = count, .length = 256},
                Ramp{.start = 0.9F, .end = 0.1F, .left = count + 9, .length = 300},
            };
            CHECK(pans_almost_equal(*loops, count, 2, [&](const MixLoops& version, float* out) {
                version.pan_stereo_ramp(samples.data(), ramps.data(), out, count);
            }));
        }
    }
}
