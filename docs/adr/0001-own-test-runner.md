# 1. Use a small own test runner, not a third-party test framework

Status: accepted (2026-12-04). ADR 0004 adds the runner to the family
files, which are the same in all libraries.

## Context

Rakit libraries build with exceptions and RTTI off, everywhere, tests
included, so that all targets use the same standard library mode. The core
must depend only on the C++ standard library, and later the tests must run on
console development kits. The test programs check behavior through the public
C API and through a few module interfaces; they need only simple checks.

Third-party frameworks (doctest, Catch2, GoogleTest) can work with exceptions
off, but each one adds a download or a vendored copy, a license to track, and
behavior that changes when exceptions are off (for example, `REQUIRE` stops
the program in place of the test case).

## Decision

Each library has a small test runner in `tests/support/rakit_test.hpp` and
`tests/support/rakit_test_main.cpp`: `TEST_CASE`, `CHECK`, `REQUIRE`, a name
filter, `--list`, and `--shard`. CTest runs each test program. `--shard 2/8`
runs the second of 8 parts of the test cases, so CTest can run one slow
program as tests that run at the same time (`SHARDS` of `rakit_add_test`).

## Consequences

- No download at configure time and no third-party code in the tests.
- The runner has fewer features than a full framework (no value printing on a
  failed check, no subcases). Add a feature only when a test needs it.
- If the runner becomes too limited, a later decision can replace it. The
  macro names are the same as in doctest, so the change is small.
