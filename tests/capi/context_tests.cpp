// Tests of rkau_context_create and rkau_context_destroy.
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"

#include <cstddef>
#include <cstdint>

using rakit::test::TestContext;
using rakit::test::TestHost;

TEST_CASE("context create makes a context from a valid description") {
    TestHost host;
    {
        const TestContext context(host);
        REQUIRE(context.ok());
        CHECK(host.allocator.live_allocations(RKAU_MEMORY_TAG_CONTEXT) > 0);
    }
    CHECK(host.allocator.live_allocations() == 0);
    CHECK(host.allocator.errors() == 0);
}

TEST_CASE("context destroy accepts a null context") {
    CHECK(rkau_context_destroy(nullptr) == RKAU_OK);
}

TEST_CASE("context create rejects a null description and clears the output") {
    // A value that is not null, so that the test sees the clear.
    int marker = 0;
    auto* context = reinterpret_cast<rkau_context*>(&marker);
    CHECK(rkau_context_create(nullptr, &context) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(context == nullptr);
}

TEST_CASE("context create rejects a null output") {
    TestHost host;
    const rkau_context_desc desc = host.context_desc();
    CHECK(rkau_context_create(&desc, nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(host.allocator.live_allocations() == 0);
}

TEST_CASE("context create rejects a struct size that is too small or too large") {
    TestHost host;
    rkau_context_desc desc = host.context_desc();
    rkau_context* context = nullptr;
    // The struct before its newest field, less one byte.
    desc.struct_size = offsetof(rkau_context_desc, clock) - 1;
    CHECK(rkau_context_create(&desc, &context) == RKAU_ERROR_INVALID_STRUCT_SIZE);
    desc.struct_size = sizeof(rkau_context_desc) + 1;
    CHECK(rkau_context_create(&desc, &context) == RKAU_ERROR_INVALID_STRUCT_SIZE);
    desc.struct_size = 0;
    CHECK(rkau_context_create(&desc, &context) == RKAU_ERROR_INVALID_STRUCT_SIZE);
    CHECK(context == nullptr);
    CHECK(host.allocator.live_allocations() == 0);
}

TEST_CASE("context create rejects another minor or major version before 1.0") {
    TestHost host;
    rkau_context_desc desc = host.context_desc();
    rkau_context* context = nullptr;
    desc.version = RKAU_MAKE_VERSION(RKAU_VERSION_MAJOR, RKAU_VERSION_MINOR + 1, 0);
    CHECK(rkau_context_create(&desc, &context) == RKAU_ERROR_VERSION_MISMATCH);
    desc.version = RKAU_MAKE_VERSION(RKAU_VERSION_MAJOR + 1, RKAU_VERSION_MINOR, 0);
    CHECK(rkau_context_create(&desc, &context) == RKAU_ERROR_VERSION_MISMATCH);
    CHECK(context == nullptr);
    CHECK(host.allocator.live_allocations() == 0);
}

// A struct that ends before its version field has no version to check.
TEST_CASE("context create gives the size error for a struct with no version field") {
    TestHost host;
    rkau_context_desc desc = host.context_desc();
    desc.struct_size = sizeof(desc.struct_size);
    desc.version = RKAU_MAKE_VERSION(RKAU_VERSION_MAJOR, RKAU_VERSION_MINOR + 1, 0);
    rkau_context* context = nullptr;
    CHECK(rkau_context_create(&desc, &context) == RKAU_ERROR_INVALID_STRUCT_SIZE);
}

TEST_CASE("context create accepts another patch version") {
    TestHost host;
    rkau_context_desc desc = host.context_desc();
    desc.version = RKAU_MAKE_VERSION(RKAU_VERSION_MAJOR, RKAU_VERSION_MINOR, 77);
    rkau_context* context = nullptr;
    CHECK(rkau_context_create(&desc, &context) == RKAU_OK);
    CHECK(rkau_context_destroy(context) == RKAU_OK);
}

// A host with a newer header has a larger struct, and must get the version
// error, not the size error.
TEST_CASE("context create gives the version error before the size error") {
    TestHost host;
    rkau_context_desc desc = host.context_desc();
    desc.struct_size = sizeof(rkau_context_desc) + 8;
    desc.version = RKAU_MAKE_VERSION(RKAU_VERSION_MAJOR, RKAU_VERSION_MINOR + 1, 0);
    rkau_context* context = nullptr;
    CHECK(rkau_context_create(&desc, &context) == RKAU_ERROR_VERSION_MISMATCH);
}

TEST_CASE("context create rejects a missing or half-set allocator") {
    TestHost host;
    rkau_context* context = nullptr;
    rkau_context_desc desc = host.context_desc();
    desc.allocator.allocate = nullptr;
    CHECK(rkau_context_create(&desc, &context) == RKAU_ERROR_INVALID_ARGUMENT);
    desc = host.context_desc();
    desc.allocator.deallocate = nullptr;
    CHECK(rkau_context_create(&desc, &context) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(context == nullptr);
    CHECK(host.allocator.total_allocations() == 0);
}

TEST_CASE("context create rejects a half-set file interface") {
    TestHost host;
    rkau_context* context = nullptr;
    rkau_context_desc desc = host.context_desc();
    desc.files.load = nullptr;
    CHECK(rkau_context_create(&desc, &context) == RKAU_ERROR_INVALID_ARGUMENT);
    desc = host.context_desc();
    desc.files.release = nullptr;
    CHECK(rkau_context_create(&desc, &context) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(context == nullptr);
    CHECK(host.allocator.total_allocations() == 0);
}

TEST_CASE("context create accepts no file interface and no diagnostics") {
    TestHost host;
    rkau_context_desc desc = host.context_desc();
    desc.files = rkau_file_interface{};
    desc.diagnostics = rkau_diagnostic_callback{};
    rkau_context* context = nullptr;
    CHECK(rkau_context_create(&desc, &context) == RKAU_OK);
    CHECK(context != nullptr);
    CHECK(rkau_context_destroy(context) == RKAU_OK);
}

TEST_CASE("context create accepts sample rates from the lowest to the highest") {
    TestHost host;
    for (const std::uint32_t rate : {RKAU_MIN_SAMPLE_RATE, 44100U, RKAU_MAX_SAMPLE_RATE}) {
        rkau_context_desc desc = host.context_desc();
        desc.sample_rate = rate;
        rkau_context* context = nullptr;
        CHECK(rkau_context_create(&desc, &context) == RKAU_OK);
        CHECK(rkau_context_destroy(context) == RKAU_OK);
    }
}

TEST_CASE("context create rejects a sample rate outside the range") {
    TestHost host;
    for (const std::uint32_t rate : {0U, RKAU_MIN_SAMPLE_RATE - 1, RKAU_MAX_SAMPLE_RATE + 1}) {
        rkau_context_desc desc = host.context_desc();
        desc.sample_rate = rate;
        rkau_context* context = nullptr;
        CHECK(rkau_context_create(&desc, &context) == RKAU_ERROR_INVALID_ARGUMENT);
        CHECK(context == nullptr);
    }
    CHECK(host.allocator.total_allocations() == 0);
}

TEST_CASE("context create accepts stereo, 5.1 and 7.1") {
    TestHost host;
    for (const std::uint32_t channels : {2U, 6U, 8U}) {
        rkau_context_desc desc = host.context_desc();
        desc.channel_count = channels;
        rkau_context* context = nullptr;
        CHECK(rkau_context_create(&desc, &context) == RKAU_OK);
        CHECK(rkau_context_destroy(context) == RKAU_OK);
    }
}

TEST_CASE("context create rejects other channel counts") {
    TestHost host;
    for (const std::uint32_t channels : {0U, 1U, 3U, 4U, 5U, 7U, 9U, 0xFFFFFFFFU}) {
        rkau_context_desc desc = host.context_desc();
        desc.channel_count = channels;
        rkau_context* context = nullptr;
        CHECK(rkau_context_create(&desc, &context) == RKAU_ERROR_INVALID_ARGUMENT);
        CHECK(context == nullptr);
    }
    CHECK(host.allocator.total_allocations() == 0);
}

TEST_CASE("context create gives out of memory when the allocator has no memory") {
    TestHost host;
    host.allocator.fail_after(0);
    const rkau_context_desc desc = host.context_desc();
    auto* context = reinterpret_cast<rkau_context*>(&host);
    CHECK(rkau_context_create(&desc, &context) == RKAU_ERROR_OUT_OF_MEMORY);
    CHECK(context == nullptr);
    CHECK(host.allocator.live_allocations() == 0);
}

TEST_CASE("context create gives out of memory at each failed allocation and leaks nothing") {
    for (std::size_t allowed = 0;; ++allowed) {
        TestHost host;
        host.allocator.fail_after(allowed);
        const rkau_context_desc desc = host.context_desc();
        rkau_context* context = nullptr;
        const rkau_result result = rkau_context_create(&desc, &context);
        rkau_context_destroy(context);
        CHECK(host.allocator.live_allocations() == 0);
        if (result == RKAU_OK) {
            CHECK(allowed > 0);
            break;
        }
        CHECK(result == RKAU_ERROR_OUT_OF_MEMORY);
        CHECK(context == nullptr);
    }
}

TEST_CASE("context create takes pool sizes up to the limit, and 0 gives the defaults") {
    TestHost host;
    rkau_context_desc desc = host.context_desc();
    rkau_context* context = nullptr;
    // The smallest decoder pool, which has the tag POOL too, so that the
    // sizes of the other pools show.
    desc.max_decoders = 1;
    desc.decoder_memory_size = RKAU_MIN_DECODER_MEMORY_SIZE;
    desc.max_voices = 1;
    desc.max_instances = 1;
    desc.max_commands = 1;
    CHECK(rkau_context_create(&desc, &context) == RKAU_OK);
    rkau_context_destroy(context);
    desc.max_voices = RKAU_MAX_POOL_SIZE;
    desc.max_instances = RKAU_MAX_POOL_SIZE;
    desc.max_commands = RKAU_MAX_POOL_SIZE;
    CHECK(rkau_context_create(&desc, &context) == RKAU_OK);
    rkau_context_destroy(context);
    const std::size_t large = host.allocator.peak_bytes(RKAU_MEMORY_TAG_POOL);
    desc.max_voices = 0;
    desc.max_instances = 0;
    desc.max_commands = 0;
    CHECK(rkau_context_create(&desc, &context) == RKAU_OK);
    CHECK(host.allocator.live_bytes(RKAU_MEMORY_TAG_POOL) > 0);
    CHECK(host.allocator.live_bytes(RKAU_MEMORY_TAG_POOL) < large / 16);
    rkau_context_destroy(context);
}

TEST_CASE("context create rejects a pool size above the limit") {
    TestHost host;
    rkau_context* context = nullptr;
    for (int field = 0; field < 3; ++field) {
        rkau_context_desc desc = host.context_desc();
        const std::uint32_t too_large = RKAU_MAX_POOL_SIZE + 1;
        if (field == 0) {
            desc.max_voices = too_large;
        } else if (field == 1) {
            desc.max_instances = too_large;
        } else {
            desc.max_commands = too_large;
        }
        CHECK(rkau_context_create(&desc, &context) == RKAU_ERROR_INVALID_ARGUMENT);
        CHECK(context == nullptr);
    }
    CHECK(host.allocator.live_allocations() == 0);
}

// A host mistake gives a result code, never undefined behavior
// (docs/c-api-rules.md, rule 5.3).
TEST_CASE("context create rejects a block from the allocator that is not aligned") {
    TestHost host;
    host.allocator.misalign(true);
    const rkau_context_desc desc = host.context_desc();
    rkau_context* context = nullptr;
    CHECK(rkau_context_create(&desc, &context) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(context == nullptr);
    CHECK(host.allocator.live_allocations() == 0);
    CHECK(host.allocator.errors() == 0);
}

TEST_CASE("context create makes contexts that do not share memory") {
    TestHost first_host;
    TestHost second_host;
    {
        const TestContext first(first_host);
        const TestContext second(second_host);
        REQUIRE(first.ok());
        REQUIRE(second.ok());
        CHECK(first.get() != second.get());
        CHECK(first_host.allocator.live_allocations() > 0);
        CHECK(second_host.allocator.live_allocations() > 0);
    }
    CHECK(first_host.allocator.live_allocations() == 0);
    CHECK(second_host.allocator.live_allocations() == 0);
}

TEST_CASE("context create takes the stream and decoder settings at their limits") {
    TestHost host;
    rkau_context* context = nullptr;
    rkau_context_desc desc = host.context_desc();
    desc.max_streams = 1;
    desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    desc.max_decoders = 1;
    desc.decoder_memory_size = RKAU_MIN_DECODER_MEMORY_SIZE;
    CHECK(rkau_context_create(&desc, &context) == RKAU_OK);
    CHECK(host.allocator.live_bytes(RKAU_MEMORY_TAG_STREAM) >=
          std::size_t{RKAU_MIN_STREAM_BLOCK_SIZE} * (RKAU_MIN_STREAM_BLOCKS_AHEAD + 1));
    CHECK(rkau_context_destroy(context) == RKAU_OK);
    desc.stream_block_size = RKAU_MAX_STREAM_BLOCK_SIZE;
    desc.stream_blocks_ahead = RKAU_MAX_STREAM_BLOCKS_AHEAD;
    desc.decoder_memory_size = RKAU_MAX_DECODER_MEMORY_SIZE;
    CHECK(rkau_context_create(&desc, &context) == RKAU_OK);
    CHECK(rkau_context_destroy(context) == RKAU_OK);
    // The defaults: 16 streams of 5 blocks of 32 KiB.
    const rkau_context_desc defaults = host.context_desc();
    CHECK(rkau_context_create(&defaults, &context) == RKAU_OK);
    CHECK(host.allocator.live_bytes(RKAU_MEMORY_TAG_STREAM) >= std::size_t{16} * 5 * 32768);
    CHECK(host.allocator.live_bytes(RKAU_MEMORY_TAG_POOL) >= std::size_t{32} * 262144);
    CHECK(rkau_context_destroy(context) == RKAU_OK);
    CHECK(host.allocator.live_allocations() == 0);
}

TEST_CASE("context create rejects stream and decoder settings out of range") {
    TestHost host;
    for (int field = 0; field < 9; ++field) {
        rkau_context_desc desc = host.context_desc();
        switch (field) {
        case 0:
            desc.max_streams = RKAU_MAX_POOL_SIZE + 1;
            break;
        case 1:
            desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE - 1;
            break;
        case 2:
            desc.stream_block_size = RKAU_MAX_STREAM_BLOCK_SIZE + 1;
            break;
        case 3:
            desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD - 1;
            break;
        case 4:
            desc.stream_blocks_ahead = RKAU_MAX_STREAM_BLOCKS_AHEAD + 1;
            break;
        case 5:
            desc.max_decoders = RKAU_MAX_POOL_SIZE + 1;
            break;
        case 6:
            desc.decoder_memory_size = RKAU_MIN_DECODER_MEMORY_SIZE - 1;
            break;
        case 7:
            desc.decoder_memory_size = RKAU_MAX_DECODER_MEMORY_SIZE + 1;
            break;
        default:
            // A stream interface needs all three functions.
            desc.streams.close = nullptr;
            break;
        }
        rkau_context* context = nullptr;
        CHECK(rkau_context_create(&desc, &context) == RKAU_ERROR_INVALID_ARGUMENT);
        CHECK(context == nullptr);
    }
    rkau_context_desc desc = host.context_desc();
    desc.streams.read = nullptr;
    rkau_context* context = nullptr;
    CHECK(rkau_context_create(&desc, &context) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(host.allocator.total_allocations() == 0);
}
