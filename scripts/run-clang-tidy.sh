#!/bin/sh
# Runs clang-tidy on each C++ source file and each header in src/, with the
# compile commands of a build directory. The checks are in .clang-tidy and
# tests/.clang-tidy, and each warning is an error.
#
#   scripts/run-clang-tidy.sh BUILD_DIR
#
# Use a build made with Clang, for example:
#
#   CC=clang CXX=clang++ cmake --preset ci-sanitize -B build/clang
#   cmake --build build/clang
#   scripts/run-clang-tidy.sh build/clang
#
# Exit status: 0 if there is no warning, 1 if there are warnings, 2 on a usage
# or tool error.
#
# Needs: git, and clang-tidy at the version in scripts/tools-requirements.txt.
set -eu

if [ $# -ne 1 ]; then
    echo "usage: $0 BUILD_DIR" >&2
    exit 2
fi
if [ ! -d "$1" ]; then
    echo "run-clang-tidy: no directory $1" >&2
    exit 2
fi
build=$(cd "$1" && pwd)

root=$(git rev-parse --show-toplevel)
cd "$root"

if ! command -v clang-tidy >/dev/null 2>&1; then
    echo "run-clang-tidy: 'clang-tidy' not found (see scripts/tools-requirements.txt)" >&2
    exit 2
fi
expected=$(sed -n 's/^clang-tidy==//p' scripts/tools-requirements.txt)
actual=$(clang-tidy --version | sed -n 's/.*LLVM version \([0-9.]*\).*/\1/p')
if [ "$actual" != "$expected" ]; then
    echo "run-clang-tidy: clang-tidy $actual found, but CI uses $expected" \
        "(see scripts/tools-requirements.txt)" >&2
    exit 2
fi
if [ ! -f "$build/compile_commands.json" ]; then
    echo "run-clang-tidy: no compile_commands.json in $build" >&2
    exit 2
fi

# A NOLINT comment must name its checks and give a reason
# (docs/coding-conventions.md, section 6). clang-tidy accepts a bare NOLINT.
check_name='[a-z][a-z0-9.-]*(,[a-z][a-z0-9.-]*)*'
bad_nolint=$(git ls-files -z '*.c' '*.h' '*.cpp' '*.hpp' | xargs -0 grep -nE 'NOLINT' /dev/null |
    grep -vE "NOLINT(NEXTLINE|BEGIN)?\($check_name\): [^ ]|NOLINTEND\($check_name\)" || true)
if [ -n "$bad_nolint" ]; then
    echo "$bad_nolint" >&2
    echo "run-clang-tidy: a NOLINT comment must name its checks and give a reason:" \
        "// NOLINTNEXTLINE(check-name): reason" >&2
    exit 1
fi

jobs=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)
# Each header in src/ is checked on its own too, so that it gets the checks of
# src/ even when only test code includes it. The benchmarks are tools for
# development that the coding conventions do not cover, and the comparison
# programs need the headers of other libraries.
if ! git ls-files -z '*.cpp' 'src/*.hpp' ':!:benchmarks/' |
    xargs -0 -n 4 -P "$jobs" clang-tidy -p "$build" --quiet; then
    echo "run-clang-tidy: clang-tidy found problems" >&2
    exit 1
fi
echo "run-clang-tidy: no problems"
