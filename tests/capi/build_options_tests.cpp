#include "rakit_audio.h"
#include "rakit_test.hpp"

// The library gives the build options that it was built with
// (docs/c-api-rules.md, section 10). The test build gives the expected bits
// from the CMake options.
TEST_CASE("library reports the build options of its build") {
    CHECK(rkau_get_build_options() == RAKIT_TEST_BUILD_OPTIONS);
}
