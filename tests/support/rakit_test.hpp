// Small test runner for Rakit libraries.
//
// It needs no exceptions, no RTTI and no third-party code (see
// docs/adr/0001-own-test-runner.md). Usage:
//
//   TEST_CASE("context can be made and destroyed") {
//       REQUIRE(make_thing() != nullptr);  // stops this test case on failure
//       CHECK(count() == 1);               // records the failure and goes on
//   }
//
// Run the program with no arguments to run all test cases, with a text to run
// only the test cases whose name contains that text, or with --list. A run
// with no test case fails.
//
// Write one TEST_CASE per line: the line number makes the name of its
// function.
#pragma once

namespace rakit::test {

using TestFunction = void (*)();

struct TestCase {
    const char* name;
    const char* file;
    int line;
    TestFunction function;
    TestCase* next;
};

// Adds a test case to the list of all test cases. Always returns true.
bool register_test_case(TestCase& test_case) noexcept;

// Records a failed check in the test case that runs now.
void report_failure(const char* file, int line, const char* expression) noexcept;

} // namespace rakit::test

#define RAKIT_TEST_CONCAT_INNER(a, b) a##b
#define RAKIT_TEST_CONCAT(a, b) RAKIT_TEST_CONCAT_INNER(a, b)

#define RAKIT_TEST_CASE_WITH_ID(name, id)                                                          \
    static void id();                                                                              \
    static ::rakit::test::TestCase RAKIT_TEST_CONCAT(id, _case){name, __FILE__, __LINE__, &(id),   \
                                                                nullptr};                          \
    [[maybe_unused]] static const bool RAKIT_TEST_CONCAT(id, _registered) =                        \
        ::rakit::test::register_test_case(RAKIT_TEST_CONCAT(id, _case));                           \
    static void id()

#define TEST_CASE(name) RAKIT_TEST_CASE_WITH_ID(name, RAKIT_TEST_CONCAT(rakit_test_case_, __LINE__))

#define CHECK(expression)                                                                          \
    ((expression) ? static_cast<void>(0)                                                           \
                  : ::rakit::test::report_failure(__FILE__, __LINE__, #expression))

#define REQUIRE(expression)                                                                        \
    do {                                                                                           \
        if (!(expression)) {                                                                       \
            ::rakit::test::report_failure(__FILE__, __LINE__, #expression);                        \
            return;                                                                                \
        }                                                                                          \
    } while (false)
