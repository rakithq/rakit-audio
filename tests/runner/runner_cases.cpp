// Test cases for the self-test of the test runner (check_runner.cmake). Two of
// them fail on purpose.
#include "rakit_test.hpp"

namespace {

// Gives a value that is not a constant expression, so that a check of it is
// not a constant condition for the compiler.
int value_of(int value) noexcept {
    return value;
}

} // namespace

TEST_CASE("passing case") {
    const int two = value_of(2);
    CHECK(two == 2);
    REQUIRE(two + two == 4);
}

TEST_CASE("failing checks") {
    const int one = value_of(1);
    CHECK(one == 2);
    CHECK(one == 3);
}

TEST_CASE("failing require") {
    const int one = value_of(1);
    REQUIRE(one == 2);
    const bool reached_after_require = true;
    CHECK(!reached_after_require);
}
