#!/bin/sh
# Tests scripts/check-format.sh and scripts/run-clang-tidy.sh with fake tools,
# so that the test needs no real clang-format or clang-tidy. Each case runs
# the scripts in a new git repository with copies of the scripts.
#
#   sh tests/scripts/check_scripts.sh SOURCE_DIR
#
# Exit status: 0 if all cases pass, 1 if not.
set -u

if [ $# -ne 1 ]; then
    echo "usage: $0 SOURCE_DIR" >&2
    exit 2
fi
source_dir=$(cd "$1" && pwd)
pinned_format=$(sed -n 's/^clang-format==//p' "$source_dir/scripts/tools-requirements.txt")
pinned_tidy=$(sed -n 's/^clang-tidy==//p' "$source_dir/scripts/tools-requirements.txt")

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT INT TERM
failures=0

# Fake tools. FAKE_FORMAT_VERSION and FAKE_TIDY_VERSION set the version they
# print, FAKE_STATUS sets their exit status, and the fake clang-tidy writes its
# arguments to FAKE_LOG. A case sets these with env in its command: some shells
# keep an assignment in front of a function call after the call.
mkdir "$work/bin"
cat >"$work/bin/clang-format" <<'EOF'
#!/bin/sh
if [ "$1" = "--version" ]; then
    echo "clang-format version $FAKE_FORMAT_VERSION"
    exit 0
fi
exit "${FAKE_STATUS:-0}"
EOF
cat >"$work/bin/clang-tidy" <<'EOF'
#!/bin/sh
if [ "$1" = "--version" ]; then
    printf 'LLVM (http://llvm.org/):\n  LLVM version %s\n' "$FAKE_TIDY_VERSION"
    exit 0
fi
printf '%s\n' "$@" >>"$FAKE_LOG"
exit "${FAKE_STATUS:-0}"
EOF
chmod +x "$work/bin/clang-format" "$work/bin/clang-tidy"
PATH="$work/bin:$PATH"
export FAKE_LOG="$work/tidy.log"

# Makes a new repository in $work/repo with the scripts and one source file.
# Sets `repo`.
make_repo() {
    repo="$work/repo"
    rm -rf "$repo"
    mkdir -p "$repo/scripts" "$repo/src" "$repo/build"
    for file in check-format.sh run-clang-tidy.sh tools-requirements.txt; do
        cp "$source_dir/scripts/$file" "$repo/scripts/$file"
    done
    echo 'int main() { return 0; }' >"$repo/src/main.cpp"
    echo '[]' >"$repo/build/compile_commands.json"
    git -C "$repo" init -q
    git -C "$repo" add scripts src
    : >"$FAKE_LOG"
}

# Runs a command in the repository and checks its exit status.
#   expect NAME STATUS COMMAND...
expect() {
    name=$1
    expected=$2
    shift 2
    (cd "$repo" && "$@") >"$work/output" 2>&1
    status=$?
    if [ "$status" -ne "$expected" ]; then
        echo "FAILED: $name: exit status $status, expected $expected" >&2
        sed 's/^/    /' "$work/output" >&2
        failures=$((failures + 1))
    fi
}

export FAKE_FORMAT_VERSION="$pinned_format"
export FAKE_TIDY_VERSION="$pinned_tidy"

make_repo
expect "check-format passes when clang-format passes" 0 env FAKE_STATUS=0 sh scripts/check-format.sh
expect "check-format fails when clang-format fails" 1 env FAKE_STATUS=1 sh scripts/check-format.sh
expect "check-format stops on another clang-format version" 2 \
    env FAKE_FORMAT_VERSION=0.0.1 sh scripts/check-format.sh

make_repo
expect "run-clang-tidy passes when clang-tidy passes" 0 \
    env FAKE_STATUS=0 sh scripts/run-clang-tidy.sh build
expect "run-clang-tidy fails when clang-tidy fails" 1 \
    env FAKE_STATUS=1 sh scripts/run-clang-tidy.sh build
expect "run-clang-tidy stops on another clang-tidy version" 2 \
    env FAKE_TIDY_VERSION=0.0.1 sh scripts/run-clang-tidy.sh build
expect "run-clang-tidy needs a build directory" 2 sh scripts/run-clang-tidy.sh
expect "run-clang-tidy stops on a missing build directory" 2 \
    sh scripts/run-clang-tidy.sh no-such-directory
expect "run-clang-tidy stops when there are no compile commands" 2 \
    sh scripts/run-clang-tidy.sh src

# Adds a source file with one line to the repository.
add_source() {
    echo "$1" >"$repo/src/extra.cpp"
    git -C "$repo" add src/extra.cpp
}

make_repo
add_source 'int x = 0; // NOLINT'
expect "run-clang-tidy fails on a NOLINT with no check" 1 sh scripts/run-clang-tidy.sh build
add_source 'int x = 0; // NOLINT(*): all checks'
expect "run-clang-tidy fails on a NOLINT for all checks" 1 sh scripts/run-clang-tidy.sh build
add_source '// NOLINTNEXTLINE(misc-use-internal-linkage)'
expect "run-clang-tidy fails on a NOLINT with no reason" 1 sh scripts/run-clang-tidy.sh build
add_source '// NOLINTNEXTLINE(misc-use-internal-linkage): external linkage keeps the call.'
expect "run-clang-tidy accepts a NOLINT with a check and a reason" 0 \
    sh scripts/run-clang-tidy.sh build
add_source '// NOLINTEND(misc-use-internal-linkage)'
expect "run-clang-tidy accepts a NOLINTEND with a check" 0 sh scripts/run-clang-tidy.sh build

# A header in src/ that only test code includes must get the checks of src/,
# so the script also gives each header in src/ to clang-tidy.
make_repo
mkdir -p "$repo/src/core"
echo '#pragma once' >"$repo/src/core/module.hpp"
git -C "$repo" add src/core/module.hpp
expect "run-clang-tidy passes with a header in src" 0 sh scripts/run-clang-tidy.sh build
if ! grep -q 'src/core/module.hpp' "$FAKE_LOG"; then
    echo "FAILED: run-clang-tidy does not check the headers in src on their own" >&2
    failures=$((failures + 1))
fi

# The benchmarks are tools for development: the coding conventions do not
# cover them, and the comparison programs need the headers of other
# libraries, so the script does not give them to clang-tidy.
make_repo
mkdir -p "$repo/benchmarks/capi"
echo 'int main() { return 0; }' >"$repo/benchmarks/capi/bench.cpp"
git -C "$repo" add benchmarks
expect "run-clang-tidy passes with a benchmark" 0 sh scripts/run-clang-tidy.sh build
if grep -q 'benchmarks/' "$FAKE_LOG"; then
    echo "FAILED: run-clang-tidy checks the benchmarks" >&2
    failures=$((failures + 1))
fi

if [ "$failures" -ne 0 ]; then
    echo "$failures cases failed" >&2
    exit 1
fi
echo "all cases passed"
