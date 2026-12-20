#!/bin/sh
# Tests the --options mode of scripts/abi-check.sh with fake tools, so that
# the test needs no real build and no libabigail. The fake cmake "installs" a
# header and a library for each preset, and the fake abidiff exits with
# FAKE_ABIDIFF_STATUS. Each case runs the script in a new git repository.
#
#   sh tests/scripts/check_abi_check.sh SOURCE_DIR
#
# Exit status: 0 if all cases pass, 1 if not.
set -u

if [ $# -ne 1 ]; then
    echo "usage: $0 SOURCE_DIR" >&2
    exit 2
fi
source_dir=$(cd "$1" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT INT TERM
failures=0

# Fake tools. A case sets these with env in its command:
#   FAKE_PRESETS          the configure presets that cmake lists
#   FAKE_OPTIONS_HEADER   the header text that the abi-options build installs
#   FAKE_OPTIONS_LIBRARY  a second library that the abi-options build installs
#   FAKE_ABIDIFF_STATUS   the exit status of abidiff
mkdir "$work/bin"
cat >"$work/bin/cmake" <<'EOF'
#!/bin/sh
case "$1" in
--list-presets=configure)
    for preset in $FAKE_PRESETS; do
        echo "  \"$preset\""
    done
    ;;
--preset)
    preset=$2
    shift 2
    build=""
    prefix=""
    while [ $# -gt 0 ]; do
        case "$1" in
        -B) build=$2; shift ;;
        -DCMAKE_INSTALL_PREFIX=*) prefix=${1#-DCMAKE_INSTALL_PREFIX=} ;;
        esac
        shift
    done
    mkdir -p "$build"
    printf '%s\n%s\n' "$preset" "$prefix" >"$build/fake"
    ;;
--build) ;;
--install)
    preset=$(sed -n 1p "$2/fake")
    prefix=$(sed -n 2p "$2/fake")
    mkdir -p "$prefix/include" "$prefix/lib"
    echo "int rkxx_get_version(void);" >"$prefix/include/rakit_xx.h"
    : >"$prefix/lib/librakit_xx.so"
    if [ "$preset" = "abi-options" ]; then
        if [ -n "${FAKE_OPTIONS_HEADER:-}" ]; then
            echo "$FAKE_OPTIONS_HEADER" >"$prefix/include/rakit_xx.h"
        fi
        if [ -n "${FAKE_OPTIONS_LIBRARY:-}" ]; then
            : >"$prefix/lib/$FAKE_OPTIONS_LIBRARY"
        fi
    fi
    ;;
esac
exit 0
EOF
cat >"$work/bin/abidiff" <<'EOF'
#!/bin/sh
exit "${FAKE_ABIDIFF_STATUS:-0}"
EOF
printf '#!/bin/sh\nexit 0\n' >"$work/bin/abidw"
chmod +x "$work/bin/cmake" "$work/bin/abidiff" "$work/bin/abidw"
PATH="$work/bin:$PATH"

repo="$work/repo"
mkdir -p "$repo/scripts"
cp "$source_dir/scripts/abi-check.sh" "$repo/scripts/"
git -C "$repo" init -q

# Runs the script and checks its exit status and a line of its output.
#   expect NAME STATUS EXPECTED_LINE [VAR=VALUE...]
expect() {
    name=$1
    expected_status=$2
    expected_line=$3
    shift 3
    output=$(cd "$repo" && env FAKE_PRESETS="abi abi-options" "$@" \
        sh scripts/abi-check.sh --options 2>&1)
    status=$?
    if [ "$status" -ne "$expected_status" ]; then
        echo "FAILED: $name: exit status $status, expected $expected_status" >&2
        printf '%s\n' "$output" | sed 's/^/    /' >&2
        failures=$((failures + 1))
    elif ! printf '%s\n' "$output" | grep -Fqx "$expected_line"; then
        echo "FAILED: $name: no line '$expected_line' in" >&2
        printf '%s\n' "$output" | sed 's/^/    /' >&2
        failures=$((failures + 1))
    fi
}

expect "no abi-options preset" 0 \
    "abi-check: no 'abi-options' preset, so the build options have nothing to compare." \
    FAKE_PRESETS="abi"
expect "same ABI" 0 "abi-check: the build options do not change the ABI of ./lib/librakit_xx.so"
expect "changed ABI" 1 "abi-check: the build options change the ABI of ./lib/librakit_xx.so" \
    FAKE_ABIDIFF_STATUS=4
expect "incompatible ABI" 1 "abi-check: the build options change the ABI of ./lib/librakit_xx.so" \
    FAKE_ABIDIFF_STATUS=12
expect "abidiff error" 2 "abi-check: abidiff failed on ./lib/librakit_xx.so (status 1)" \
    FAKE_ABIDIFF_STATUS=1
expect "changed header" 1 "abi-check: the build options change the public headers" \
    FAKE_OPTIONS_HEADER="int rkxx_get_version(int);"
expect "other libraries" 1 "abi-check: the build options change the list of shared libraries" \
    FAKE_OPTIONS_LIBRARY=librakit_xx_more.so

if [ "$failures" -ne 0 ]; then
    echo "$failures case(s) failed" >&2
    exit 1
fi
echo "all cases passed"
