#!/bin/sh
# Tests scripts/check-build-options.sh with a small library.
#
#   sh tests/scripts/check_build_options.sh SOURCE_DIR
#
# Exit status: 0 if all cases pass, 1 if not.
set -u

if [ $# -ne 1 ]; then
    echo "usage: $0 SOURCE_DIR" >&2
    exit 2
fi
source_dir="$(cd "$1" && pwd)"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT INT TERM
failures=0

# A library with two options, RKXX_FEATURE and RKXX_MODE, in all the places
# that the script checks.
library="$work/library"
make_library() {
    rm -rf "$library"
    mkdir -p "$library/scripts" "$library/src" "$library/include" "$library/config" \
        "$library/tests/foreign_build"
    cp "$source_dir/scripts/check-build-options.sh" "$library/scripts/"
    cat >"$library/src/rkxx_build_options.h" <<'END'
#pragma once
#if defined(RKXX_USER_CONFIG)
#include RKXX_USER_CONFIG
#endif
#if defined(RKXX_CMAKE_FEATURE)
#error "RKXX_FEATURE: set the CMake option RAKIT_XX_FEATURE, not RKXX_USER_CONFIG"
#define RKXX_FEATURE RKXX_CMAKE_FEATURE
#endif
#if defined(RKXX_CMAKE_MODE)
#error "RKXX_MODE: set the CMake option RAKIT_XX_MODE, not RKXX_USER_CONFIG"
#define RKXX_MODE RKXX_CMAKE_MODE
#endif
END
    cat >"$library/CMakePresets.json" <<'END'
{
  "version": 6,
  "configurePresets": [
    { "name": "abi", "cacheVariables": { "BUILD_SHARED_LIBS": "ON" } },
    {
      "name": "abi-options",
      "inherits": "abi",
      "cacheVariables": { "RAKIT_XX_FEATURE": "OFF", "RAKIT_XX_MODE": "b" }
    }
  ]
}
END
    printf '/* #define RKXX_FEATURE 0 */\n/* #define RKXX_MODE RKXX_MODE_B */\n' \
        >"$library/config/rakit_xx_config_example.h"
    printf '#define RKXX_FEATURE 0\n#define RKXX_MODE RKXX_MODE_B\n' \
        >"$library/tests/foreign_build/user_config.h"
    printf 'target_compile_definitions(x PRIVATE RKXX_CMAKE_FEATURE=1 RKXX_CMAKE_MODE=2)\n' \
        >"$library/CMakeLists.txt"
    printf '#define RKXX_BUILD_OPTION_FEATURE 1u\n#define RKXX_MODE_COUNT 2\n' \
        >"$library/include/rakit_xx.h"
}

# Runs the script and checks its exit status and its standard output.
#   expect NAME STATUS EXPECTED_OUTPUT
expect() {
    name=$1
    expected_status=$2
    expected_output=$3
    output=$(cd "$library" && sh scripts/check-build-options.sh 2>"$work/errors")
    status=$?
    if [ "$status" -ne "$expected_status" ]; then
        echo "FAILED: $name: exit status $status, expected $expected_status" >&2
        sed 's/^/    /' "$work/errors" >&2
        failures=$((failures + 1))
    elif [ "$output" != "$expected_output" ]; then
        echo "FAILED: $name: output is" >&2
        printf '%s\n' "$output" | sed 's/^/    /' >&2
        echo "  expected" >&2
        printf '%s\n' "$expected_output" | sed 's/^/    /' >&2
        failures=$((failures + 1))
    fi
}

make_library
expect "all options in place" 0 "check-build-options: build options: 2, all in place"

make_library
printf '/* #define RKXX_FEATURE 0 */\n' >"$library/config/rakit_xx_config_example.h"
expect "option missing from the example file" 1 \
    "not in the example user config file: RKXX_MODE"

make_library
printf '#define RKXX_MODE RKXX_MODE_B\n' >"$library/tests/foreign_build/user_config.h"
expect "option missing from the test user config file" 1 \
    "not in tests/foreign_build/user_config.h: RKXX_FEATURE"

make_library
printf 'target_compile_definitions(x PRIVATE RKXX_CMAKE_FEATURE=1)\n' >"$library/CMakeLists.txt"
expect "option that no CMake file sets" 1 "not set by a CMake file: RKXX_CMAKE_MODE"

make_library
mkdir -p "$library/cmake"
printf 'target_compile_definitions(x PRIVATE RKXX_CMAKE_FEATURE=1)\n' >"$library/CMakeLists.txt"
printf 'set(_defs RKXX_CMAKE_MODE=2)\n' >"$library/cmake/RakitXxOptions.cmake"
expect "option that a CMake module sets" 0 "check-build-options: build options: 2, all in place"

make_library
printf '#if RKXX_FEATURE\n#endif\n' >>"$library/include/rakit_xx.h"
expect "public header reads an option" 1 "public header reads RKXX_FEATURE: include/rakit_xx.h"

make_library
printf '#ifdef RKXX_USER_CONFIG\n#endif\n' >>"$library/include/rakit_xx.h"
expect "public header reads the user config" 1 \
    "public header reads RKXX_USER_CONFIG: include/rakit_xx.h"

make_library
mkdir -p "$library/include/more"
printf '#if RKXX_CMAKE_MODE\n#endif\n' >"$library/include/more/part.h"
expect "header in a subfolder reads a CMake option" 1 \
    "public header reads RKXX_CMAKE_MODE: include/more/part.h"

make_library
printf '/* RKXX_FEATURE and RKXX_USER_CONFIG change nothing here. */\n' >>"$library/include/rakit_xx.h"
expect "comment names an option" 0 "check-build-options: build options: 2, all in place"

make_library
printf '#define RKXX_GROUP 1 + \\\n    RKXX_MODE\n' >>"$library/include/rakit_xx.h"
expect "macro on two lines reads an option" 1 "public header reads RKXX_MODE: include/rakit_xx.h"

make_library
printf '#if 1\n#endif\nint mode(int RKXX_FEATURE_COUNT);\n' >>"$library/include/rakit_xx.h"
expect "longer name is not the option" 0 "check-build-options: build options: 2, all in place"

make_library
sed -i.bak 's/, "RAKIT_XX_MODE": "b"//' "$library/CMakePresets.json"
expect "option that the abi-options preset does not set" 1 \
    "not set by the abi-options preset: RAKIT_XX_MODE"

make_library
rm "$library/CMakePresets.json"
expect "no CMake presets" 1 "not set by the abi-options preset: RAKIT_XX_FEATURE
not set by the abi-options preset: RAKIT_XX_MODE"

make_library
sed -i.bak 's/set the CMake option RAKIT_XX_MODE/set the CMake option/' \
    "$library/src/rkxx_build_options.h"
expect "option with no CMake option in its error" 1 \
    "no CMake option in the #error of RKXX_MODE in src/rkxx_build_options.h"

# A library with no options: the check still looks at the public headers,
# and needs no preset.
make_library
printf '#pragma once\n#if defined(RKXX_USER_CONFIG)\n#include RKXX_USER_CONFIG\n#endif\n' \
    >"$library/src/rkxx_build_options.h"
: >"$library/tests/foreign_build/user_config.h"
rm "$library/CMakePresets.json"
expect "library with no options" 0 "check-build-options: build options: 0, all in place"

make_library
rm "$library/config/rakit_xx_config_example.h"
expect "no example file" 2 ""

make_library
rm "$library/src/rkxx_build_options.h"
expect "no build options header" 2 ""

make_library
cp "$library/src/rkxx_build_options.h" "$library/src/rkyy_build_options.h"
expect "two build options headers" 2 ""

if [ "$failures" -ne 0 ]; then
    echo "$failures case(s) failed" >&2
    exit 1
fi
echo "all cases passed"
