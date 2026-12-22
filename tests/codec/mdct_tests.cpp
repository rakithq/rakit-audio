// Tests of the inverse MDCT with SIMD instructions, against its definition in
// the Vorbis I specification. The tests of the decoder (vorbis_tests.cpp)
// compare whole files.
#include "rkau_build_options.h"

#include "codec/mdct.hpp"
#include "codec/vorbis_stb.h"
#include "rakit_test.hpp"
#include "simd/cpu.hpp"
#include "simd/target.hpp" // IWYU pragma: keep

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <vector>

using rakit::audio::codec::best_mdct;
using rakit::audio::codec::find_mdct;
using rakit::simd::InstructionSet;
using rakit::simd::vector_instructions;

namespace {

// What a transform must not change after its last float.
constexpr float guard = 7.0F;
constexpr std::size_t guard_count = 16;

std::vector<const RakitAudioVorbisMdct*> all_versions() {
    std::vector<const RakitAudioVorbisMdct*> versions;
    for (const InstructionSet instructions : vector_instructions) {
        if (const RakitAudioVorbisMdct* mdct = find_mdct(instructions)) {
            versions.push_back(mdct);
        }
    }
    return versions;
}

std::vector<float> guarded(std::size_t size) {
    std::vector<float> values(size + guard_count, 0.0F);
    std::fill_n(values.end() - guard_count, guard_count, guard);
    return values;
}

bool has_guard(const std::vector<float>& values) {
    return std::all_of(values.end() - guard_count, values.end(),
                       [](float value) { return value == guard; });
}

// `size` / 2 values of noise whose transform has a level of about 1.
std::vector<double> noise_spectrum(std::size_t size) {
    std::vector<double> spectrum(size / 2);
    std::uint32_t state = 1;
    for (double& value : spectrum) {
        state = (state * 1664525U) + 1013904223U;
        value = ((static_cast<double>(state >> 8U) / 8388608.0) - 1.0) /
                std::sqrt(static_cast<double>(size) / 6.0);
        // The transform gets floats.
        value = static_cast<double>(static_cast<float>(value));
    }
    return spectrum;
}

// The definition: sample i is the sum over all k of
// spectrum[k] * cos(pi / (2 * size) * (2 * i + 1 + size / 2) * (2 * k + 1)).
std::vector<double> transform_by_definition(const std::vector<double>& spectrum) {
    const std::size_t size = spectrum.size() * 2;
    // The angles are multiples of pi / (2 * size), so they repeat.
    std::vector<double> cosines(size * 4);
    for (std::size_t step = 0; step < cosines.size(); ++step) {
        cosines[step] =
            std::cos(std::numbers::pi * static_cast<double>(step) / static_cast<double>(size * 2));
    }
    std::vector<double> samples(size, 0.0);
    for (std::size_t index = 0; index < size; ++index) {
        const std::size_t step = (2 * index) + 1 + (size / 2);
        for (std::size_t value = 0; value < spectrum.size(); ++value) {
            samples[index] += spectrum[value] * cosines[step * ((2 * value) + 1) % (size * 4)];
        }
    }
    return samples;
}

struct Result {
    double largest_error = 0.0;
    bool guards = false;
};

Result compare(const RakitAudioVorbisMdct& mdct, const std::vector<double>& spectrum,
               const std::vector<double>& expected) {
    const std::size_t size = expected.size();
    const int count = static_cast<int>(size);
    std::vector<float> rotations = guarded(size / 2);
    std::vector<float> turns = guarded(size / 2);
    std::vector<float> work = guarded(size / 2);
    std::vector<float> samples = guarded(size);
    std::ranges::transform(spectrum, samples.begin(),
                           [](double value) { return static_cast<float>(value); });
    mdct.make_tables(count, rotations.data(), turns.data());
    mdct.transform(rotations.data(), turns.data(), samples.data(), count, work.data());
    Result result;
    for (std::size_t index = 0; index < size; ++index) {
        const double error = std::abs(static_cast<double>(samples[index]) - expected[index]);
        // The negation also finds a NaN.
        if (!(error <= result.largest_error)) {
            result.largest_error = error;
        }
    }
    result.guards =
        has_guard(rotations) && has_guard(turns) && has_guard(work) && has_guard(samples);
    return result;
}

} // namespace

TEST_CASE("mdct: a processor with SIMD instructions uses them") {
#if RKAU_SIMD && (defined(RAKIT_SIMD_X64) || defined(RAKIT_SIMD_ARM64))
    REQUIRE(!all_versions().empty());
    CHECK(best_mdct() == all_versions().front());
#else
    CHECK(all_versions().empty());
    CHECK(best_mdct() == nullptr);
#endif
    CHECK(find_mdct(InstructionSet::plain) == nullptr);
}

TEST_CASE("mdct: each version gives the samples of the definition for each block size") {
    for (std::size_t size = 64; size <= 8192; size *= 2) {
        const std::vector<double> spectrum = noise_spectrum(size);
        const std::vector<double> expected = transform_by_definition(spectrum);
        for (const RakitAudioVorbisMdct* mdct : all_versions()) {
            const Result result = compare(*mdct, spectrum, expected);
            CHECK(result.largest_error < 2e-6);
            CHECK(result.guards);
        }
    }
}
