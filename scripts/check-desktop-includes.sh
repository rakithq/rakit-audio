#!/bin/sh
# Checks that no core file of the library includes a desktop header
# (the desktop helpers ADR in docs/adr). The desktop module is
# the only module that calls the operating system, and the core must build
# without it.
#
#   scripts/check-desktop-includes.sh
#
# Run it in the root folder of the library. The core files are the C and C++
# files (source, header and inline files) in src/, but not in src/desktop/,
# and the public headers in include/, but not the desktop headers. A desktop
# header is a header in a desktop/ folder, or a public header with a name that
# ends in _desktop.h.
#
# For each include of a desktop header in a core file, the script prints one
# line: FILE:LINE: the include.
#
# Exit status: 0 when no core file includes a desktop header, 1 when one does,
# 2 when there is no src/ folder or the script cannot read a file.
set -eu

if [ ! -d src ]; then
    echo "check-desktop-includes: run the script in the root folder of a library" >&2
    exit 2
fi

# The folders to check: src/ and, when the library has one, include/.
folders=src
if [ -d include ]; then
    folders="src include"
fi

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT INT TERM

# An include line, with spaces allowed around the #, of a path that has a
# desktop/ folder or a name that ends in _desktop.h. A backslash is also a
# folder separator, because some compilers take it. grep gives no exit status
# that tells "no match" from "cannot read", so the script looks at the error
# output instead.
find $folders -type f \( -name '*.c' -o -name '*.cc' -o -name '*.cpp' -o -name '*.cxx' \
    -o -name '*.h' -o -name '*.hh' -o -name '*.hpp' -o -name '*.hxx' -o -name '*.inl' \
    -o -name '*.ipp' \) -not -path 'src/desktop/*' -not -path 'include/*_desktop.h' \
    -exec grep -nHE \
    '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"]([^">]*[/\\])?(desktop[/\\][^">]+|[^">/\\]*_desktop\.h)[">]' \
    {} + >"$work/found" 2>"$work/errors" || true

if [ -s "$work/errors" ]; then
    cat "$work/errors" >&2
    echo "check-desktop-includes: cannot read all files" >&2
    exit 2
fi
if [ -s "$work/found" ]; then
    sort "$work/found"
    echo "check-desktop-includes: a core file includes a desktop header" >&2
    exit 1
fi
