#!/bin/sh
# Checks that no core file of the library includes a desktop header
# (the desktop helpers ADR in docs/adr). The desktop module is
# the only module that calls the operating system, and the core must build
# without it.
#
#   scripts/check-desktop-includes.sh
#
# Run it in the root folder of the library. The core files are the C and C++
# files in src/, but not in src/desktop/, and the public headers in include/,
# but not the desktop headers. A desktop header is a header in a desktop/
# folder, or a public header with a name that ends in _desktop.h.
#
# For each include of a desktop header in a core file, the script prints one
# line: FILE:LINE: the include.
#
# Exit status: 0 when no core file includes a desktop header, 1 when one does,
# 2 when there is no src/ folder.
set -eu

if [ ! -d src ]; then
    echo "check-desktop-includes: run the script in the root folder of a library" >&2
    exit 2
fi

files=$(find src include -type f \( -name '*.c' -o -name '*.h' -o -name '*.cpp' -o -name '*.hpp' \) \
    -not -path 'src/desktop/*' -not -name '*_desktop.h' 2>/dev/null | sort || true)

found=0
for file in $files; do
    # An include line, with spaces allowed around the #, of a path that has
    # a desktop/ folder or a name that ends in _desktop.h.
    matches=$(grep -nE '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"]([^">]*/)?(desktop/[^">]+|[^">/]*_desktop\.h)[">]' \
        "$file" || true)
    if [ -n "$matches" ]; then
        printf '%s\n' "$matches" | sed "s|^|$file:|"
        found=1
    fi
done

if [ "$found" -ne 0 ]; then
    echo "check-desktop-includes: a core file includes a desktop header" >&2
    exit 1
fi
