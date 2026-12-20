#!/bin/sh
# Tests scripts/check-desktop-includes.sh with a small library.
#
#   sh tests/scripts/check_desktop_includes.sh SOURCE_DIR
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

# A library whose desktop module includes the core and the desktop headers,
# as a real one does.
library="$work/library"
make_library() {
    rm -rf "$library"
    mkdir -p "$library/scripts" "$library/src/core" "$library/src/desktop" "$library/include"
    cp "$source_dir/scripts/check-desktop-includes.sh" "$library/scripts/"
    printf '#include "rakit_xx.h"\n// The core does not #include "desktop/file_system.hpp".\n' \
        >"$library/src/core/context.cpp"
    printf '#pragma once\n#include <cstddef>\n' >"$library/src/core/context.hpp"
    printf '#include "desktop/file_system.hpp"\n#include "rakit_xx_desktop.h"\n' \
        >"$library/src/desktop/files.cpp"
    printf '#pragma once\n#include "desktop/native_path.hpp"\n' \
        >"$library/src/desktop/file_system.hpp"
    printf '#include "rakit_xx.h"\n' >"$library/include/rakit_xx_desktop.h"
    printf '/* rakit_xx.h */\n' >"$library/include/rakit_xx.h"
}

# Runs the script in the library. Checks the exit status and that the output
# has `want` (empty: no output).
expect() {
    name=$1
    want_status=$2
    want=$3
    output=$(cd "$library" && sh scripts/check-desktop-includes.sh 2>&1)
    status=$?
    if [ "$status" -ne "$want_status" ]; then
        echo "FAIL $name: exit $status, want $want_status; output: $output"
        failures=$((failures + 1))
        return
    fi
    if [ -z "$want" ]; then
        if [ -n "$output" ]; then
            echo "FAIL $name: want no output, got: $output"
            failures=$((failures + 1))
            return
        fi
    else
        case "$output" in
            *"$want"*) ;;
            *)
                echo "FAIL $name: want \"$want\" in the output, got: $output"
                failures=$((failures + 1))
                return
                ;;
        esac
    fi
    echo "pass $name"
}

make_library
expect "desktop files can include desktop headers" 0 ""

make_library
printf '#include "desktop/file_system.hpp"\n' >>"$library/src/core/context.cpp"
expect "a core file that includes a desktop header fails" 1 \
    'src/core/context.cpp:3:#include "desktop/file_system.hpp"'

make_library
printf '#  include <rakit_xx_desktop.h>\n' >>"$library/src/core/context.hpp"
expect "a public desktop header in angle brackets fails" 1 \
    'src/core/context.hpp:3:#  include <rakit_xx_desktop.h>'

make_library
printf '  #include "../desktop/watch_list.hpp"\n' >>"$library/src/core/context.cpp"
expect "a path with a folder in front of desktop/ fails" 1 'src/core/context.cpp:3:'

make_library
mkdir -p "$library/src/capi"
printf '#include "rakit_xx_desktop.h"\n' >"$library/src/capi/api.c"
expect "a C file outside the core folder fails too" 1 'src/capi/api.c:1:'

make_library
printf '#include "rakit_xx_desktop.h"\n' >>"$library/include/rakit_xx.h"
expect "a public header that includes a desktop header fails" 1 'include/rakit_xx.h:2:'

make_library
printf '#include "desktop_tools.hpp"\n#include "my_desktop.hpp"\n' \
    >>"$library/src/core/context.cpp"
expect "names that only look like desktop headers pass" 0 ""

make_library
printf '#include "desktop/file_system.hpp"\n' >"$library/src/core/two words.cpp"
expect "a core file with a space in its name fails" 1 'src/core/two words.cpp:1:'

make_library
printf '#include "desktop/file_system.hpp"\n' >"$library/src/core/table.inl"
expect "a core .inl file fails" 1 'src/core/table.inl:1:'

make_library
printf '#include "desktop/file_system.hpp"\n' >"$library/src/core/table.cc"
expect "a core .cc file fails" 1 'src/core/table.cc:1:'

make_library
printf '#include "desktop/file_system.hpp"\n' >"$library/src/core/core_desktop.h"
expect "a core header with a name that ends in _desktop.h fails" 1 'src/core/core_desktop.h:1:'

make_library
printf '#include "desktop\\file_system.hpp"\n' >>"$library/src/core/context.cpp"
expect "a path with a backslash fails" 1 'src/core/context.cpp:3:'

make_library
printf '#include "..\\desktop\\watch_list.hpp"\n' >>"$library/src/core/context.cpp"
expect "a path with a backslash in front of desktop fails" 1 'src/core/context.cpp:3:'

make_library
rm -rf "$library/include"
expect "a library with no include/ folder passes" 0 ""

make_library
chmod 000 "$library/src/core/context.cpp"
if [ -r "$library/src/core/context.cpp" ]; then
    echo "skip a file that the script cannot read: the user can read all files"
else
    expect "a file that the script cannot read is an error" 2 "context.cpp"
fi
chmod 644 "$library/src/core/context.cpp"

make_library
rm -rf "$library/src"
expect "a folder with no src/ is an error" 2 "root folder of a library"

if [ "$failures" -ne 0 ]; then
    echo "$failures case(s) failed"
    exit 1
fi
