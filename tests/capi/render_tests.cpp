// Tests of rkau_context_render.
#include "global_new_counter.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

using rakit::test::TestContext;
using rakit::test::TestHost;

namespace {

// A value that a render must replace in each sample.
constexpr float not_written = 12345.0F;

// Renders `frames` frames with `channels` output channels into a buffer that
// has one more frame than needed, and gives the full buffer.
std::vector<float> render(TestHost& host, std::uint32_t channels, std::uint32_t frames,
                          rkau_result* out_result) {
    rkau_context_desc desc = host.context_desc();
    desc.channel_count = channels;
    rkau_context* context = nullptr;
    std::vector<float> samples((std::size_t{frames} + 1) * channels, not_written);
    *out_result = rkau_context_create(&desc, &context);
    if (*out_result == RKAU_OK) {
        *out_result = rkau_context_render(context, samples.data(), frames);
    }
    rkau_context_destroy(context);
    return samples;
}

} // namespace

TEST_CASE("render fills stereo, 5.1 and 7.1 frames with silence and writes no more") {
    for (const std::uint32_t channels : {2U, 6U, 8U}) {
        TestHost host;
        constexpr std::uint32_t frames = 1000;
        rkau_result result = RKAU_ERROR_INVALID_ARGUMENT;
        const std::vector<float> samples = render(host, channels, frames, &result);
        CHECK(result == RKAU_OK);
        const std::size_t written = std::size_t{frames} * channels;
        std::size_t silent = 0;
        for (std::size_t i = 0; i < written; ++i) {
            if (samples[i] == 0.0F) {
                ++silent;
            }
        }
        CHECK(silent == written);
        std::size_t untouched = 0;
        for (std::size_t i = written; i < samples.size(); ++i) {
            if (samples[i] == not_written) {
                ++untouched;
            }
        }
        CHECK(untouched == channels);
    }
}

TEST_CASE("render rejects a null context and does not write the buffer") {
    float sample = not_written;
    CHECK(rkau_context_render(nullptr, &sample, 1) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(sample == not_written);
}

TEST_CASE("render rejects a null buffer for one frame or more") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    CHECK(rkau_context_render(context.get(), nullptr, 1) == RKAU_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("render accepts zero frames with a null buffer") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    CHECK(rkau_context_render(context.get(), nullptr, 0) == RKAU_OK);
}

// The audio thread must never wait for an allocator (spec, user story 67).
TEST_CASE("render allocates no memory") {
    TestHost host;
    const TestContext context(host);
    REQUIRE(context.ok());
    std::vector<float> samples(std::size_t{4096} * 2);
    const std::size_t host_before = host.allocator.total_allocations();
    const std::size_t new_before = rakit::test::global_new_calls();
    for (int call = 0; call < 10; ++call) {
        CHECK(rkau_context_render(context.get(), samples.data(), 4096) == RKAU_OK);
    }
    CHECK(host.allocator.total_allocations() == host_before);
    CHECK(rakit::test::global_new_calls() == new_before);
}
