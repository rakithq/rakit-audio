#include "global_new_counter.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"

#include <cstddef>

#include <cstdint>

TEST_CASE("library reports the version of its header") {
    CHECK(rkau_get_version() == RKAU_VERSION);
}

// The library uses only the allocator of the host (docs/c-api-rules.md, rule
// 7.2). The heap check finds heap calls in the object files; this test finds
// them at run time.
TEST_CASE("version call does not call operator new") {
    const std::size_t before = rakit::test::global_new_calls();
    CHECK(rkau_get_version() == RKAU_VERSION);
    CHECK(rakit::test::global_new_calls() == before);
}

TEST_CASE("version packs major, minor and patch into 10, 10 and 12 bits") {
    CHECK(RKAU_MAKE_VERSION(3, 25, 1027) == 0x00C19403U);
    CHECK(RKAU_MAKE_VERSION(1, 0, 0) == 0x00400000U);
    CHECK(RKAU_MAKE_VERSION(0, 1, 0) == 0x00001000U);
    CHECK(RKAU_MAKE_VERSION(0, 0, 1) == 0x00000001U);
    CHECK(RKAU_MAKE_VERSION(1023, 1023, 4095) == 0xFFFFFFFFU);
}

TEST_CASE("version unpacks major, minor and patch") {
    const std::uint32_t version = RKAU_MAKE_VERSION(3, 25, 1027);
    CHECK(RKAU_VERSION_GET_MAJOR(version) == 3);
    CHECK(RKAU_VERSION_GET_MINOR(version) == 25);
    CHECK(RKAU_VERSION_GET_PATCH(version) == 1027);
    CHECK(RKAU_VERSION_GET_MAJOR(0xFFFFFFFFU) == 1023);
    CHECK(RKAU_VERSION_GET_MINOR(0xFFFFFFFFU) == 1023);
    CHECK(RKAU_VERSION_GET_PATCH(0xFFFFFFFFU) == 4095);
}
