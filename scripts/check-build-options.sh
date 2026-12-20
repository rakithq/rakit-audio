#!/bin/sh
# Checks the build options of the library (docs/c-api-rules.md, section 10).
#
#   scripts/check-build-options.sh
#
# Run it in the root folder of the library. The options are the names that
# the header of the build options (src/rkxx_build_options.h) gets from CMake:
# each RKXX_CMAKE_<NAME> there gives the option RKXX_<NAME>. The #error of the
# header for an option that CMake and the user config file both set names the
# CMake option: "RKXX_<NAME>: set the CMake option RAKIT_XX_<NAME>, ...".
# The script checks that:
#
# - the header names the CMake option of each option in that #error,
# - the example user config file (config/*_config_example.h) and the user
#   config file of the foreign build test (tests/foreign_build/user_config.h)
#   name each option,
# - a CMake file of the library (a CMakeLists.txt or cmake/*.cmake) sets each
#   RKXX_CMAKE_<NAME>,
# - the configure preset abi-options of CMakePresets.json sets each CMake
#   option, so that the ABI check of the build options (abi-check.sh
#   --options) compares two different builds (this check needs Python 3),
# - no public header (include/) reads an option, an RKXX_CMAKE_<NAME> or
#   RKXX_USER_CONFIG in a preprocessor line, so that an option cannot change
#   the C API or the ABI. A comment can name an option.
#
# For each problem, the script prints one line.
#
# Exit status: 0 when all is in place, 1 when not, 2 when a file is missing.
set -eu

root=$(pwd)
# The header has the prefix of the library in its name, so that a header of
# the same name in a folder of the user config file cannot take its place.
headers_found=$(find "$root/src" -maxdepth 1 -name 'rk*_build_options.h' 2>/dev/null || true)
if [ -z "$headers_found" ] || [ "$(printf '%s\n' "$headers_found" | wc -l)" -ne 1 ]; then
    echo "check-build-options: need one src/rk*_build_options.h" >&2
    exit 2
fi
header=$headers_found
header_name=${header#"$root"/}
test_config="$root/tests/foreign_build/user_config.h"
if [ ! -f "$test_config" ]; then
    echo "check-build-options: no tests/foreign_build/user_config.h" >&2
    exit 2
fi
examples=$(find "$root/config" -name '*_config_example.h' 2>/dev/null || true)
if [ -z "$examples" ] || [ "$(printf '%s\n' "$examples" | wc -l)" -ne 1 ]; then
    echo "check-build-options: need one config/*_config_example.h" >&2
    exit 2
fi
user_config=$(grep -Eo 'RK[A-Z0-9]*_USER_CONFIG' "$header" | head -n 1 || true)
if [ -z "$user_config" ]; then
    echo "check-build-options: $header_name does not include RKXX_USER_CONFIG" >&2
    exit 2
fi

# True when FILE contains NAME as a whole name.
has_name() { # NAME FILE...
    name=$1
    shift
    grep -Eq "(^|[^A-Za-z0-9_])$name([^A-Za-z0-9_]|\$)" "$@"
}

# True when a preprocessor line of FILE contains NAME as a whole name. A line
# that ends with a backslash goes on in the next line.
reads_name() { # NAME FILE
    awk -v name="$1" '
        BEGIN { pattern = "(^|[^A-Za-z0-9_])" name "([^A-Za-z0-9_]|$)" }
        continued || /^[ \t]*#/ {
            if ($0 ~ pattern) found = 1
            continued = /\\$/
        }
        END { exit found ? 0 : 1 }' "$2"
}

cmake_names=$(grep -Eo 'RK[A-Z0-9]*_CMAKE_[A-Z0-9_]+' "$header" | sort -u || true)
cmake_files=$(find "$root" \( -path "$root/build" -o -path "$root/.git" \) -prune -o \
    \( -name CMakeLists.txt -o -path "$root/cmake/*.cmake" \) -type f -print)
headers=$(find "$root/include" -type f -name '*.h' | sort)

# True when the configure preset abi-options of CMakePresets.json sets the
# cache variable NAME.
preset_sets() { # NAME
    python3 - "$root/CMakePresets.json" "$1" <<'END'
import json
import sys

try:
    with open(sys.argv[1], encoding="utf-8") as file:
        presets = json.load(file)
except (OSError, ValueError):
    sys.exit(1)
for preset in presets.get("configurePresets", []):
    if preset.get("name") == "abi-options":
        sys.exit(0 if sys.argv[2] in preset.get("cacheVariables", {}) else 1)
sys.exit(1)
END
}

problems=0
count=0
for cmake_name in $cmake_names; do
    count=$((count + 1))
    option=$(printf '%s' "$cmake_name" | sed 's/_CMAKE_/_/')
    cmake_option=$(sed -n "s/.*\"$option: set the CMake option \([A-Z0-9_]*\).*/\1/p" "$header" |
        head -n 1)
    if [ -z "$cmake_option" ]; then
        echo "no CMake option in the #error of $option in $header_name"
        problems=$((problems + 1))
    elif ! preset_sets "$cmake_option"; then
        echo "not set by the abi-options preset: $cmake_option"
        problems=$((problems + 1))
    fi
    if ! has_name "$option" "$examples"; then
        echo "not in the example user config file: $option"
        problems=$((problems + 1))
    fi
    if ! has_name "$option" "$test_config"; then
        echo "not in tests/foreign_build/user_config.h: $option"
        problems=$((problems + 1))
    fi
    # shellcheck disable=SC2086 # the paths have no spaces
    if [ -z "$cmake_files" ] || ! has_name "$cmake_name" $cmake_files; then
        echo "not set by a CMake file: $cmake_name"
        problems=$((problems + 1))
    fi
done

for file in $headers; do
    for cmake_name in $cmake_names; do
        option=$(printf '%s' "$cmake_name" | sed 's/_CMAKE_/_/')
        for name in "$option" "$cmake_name"; do
            if reads_name "$name" "$file"; then
                echo "public header reads $name: ${file#"$root"/}"
                problems=$((problems + 1))
            fi
        done
    done
    if reads_name "$user_config" "$file"; then
        echo "public header reads $user_config: ${file#"$root"/}"
        problems=$((problems + 1))
    fi
done

if [ "$problems" -ne 0 ]; then
    exit 1
fi
echo "check-build-options: build options: $count, all in place"
