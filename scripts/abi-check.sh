#!/bin/sh
# Compares the ABI of the shared libraries at BASE_REF with the working tree.
#
#   scripts/abi-check.sh BASE_REF
#   scripts/abi-check.sh --options
#
# Builds both with the "abi" CMake preset, installs them, and runs abidiff
# (libabigail) on each shared library, limited to the public headers.
#
# With --options, the script compares two builds of the working tree: the
# "abi" preset (the default build options) and the "abi-options" preset (the
# build options that are not the default). Build options must not change the
# ABI (docs/c-api-rules.md, section 10), so any difference fails, an addition
# too. A tree with no "abi-options" preset has nothing to compare.
#
# Exit status: 0 if the only changes are additions (with --options: if there
# is no change), 1 if any other change is found (a removed or changed
# function, a changed struct, a removed library), 2 on a usage or tool
# error. Set RAKIT_ABI_ALLOW_BREAK=1 to report a breaking
# change without failing, for a planned break. A planned break still fails
# when the version in the public header does not change as
# docs/c-api-rules.md, rule 8, needs.
#
# The builds go into a new temporary folder. Set RAKIT_ABI_WORK_DIR to a
# folder that does not exist to use that path: a compiler cache needs the same
# paths in each run.
#
# A struct that starts with struct_size can get new members at its end: that is
# an addition (docs/c-api-rules.md, rule 4), and scripts/abi-structs.py checks
# that its old members did not change.
#
# Needs: git, cmake, ninja, a C++ compiler, abidiff, abidw, python3. Linux
# only.
set -eu

if [ $# -ne 1 ]; then
    echo "usage: $0 BASE_REF | --options" >&2
    exit 2
fi
base_ref=$1

for tool in git cmake abidiff abidw python3; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "abi-check: '$tool' not found" >&2
        exit 2
    fi
done

root=$(git rev-parse --show-toplevel)
if [ -n "${RAKIT_ABI_WORK_DIR:-}" ]; then
    # The folder must be new: the script removes it at the end.
    if ! mkdir "$RAKIT_ABI_WORK_DIR"; then
        echo "abi-check: cannot make the folder '$RAKIT_ABI_WORK_DIR'" >&2
        exit 2
    fi
    work=$(cd "$RAKIT_ABI_WORK_DIR" && pwd)
else
    work=$(mktemp -d)
fi
cleanup() {
    git -C "$root" worktree remove --force "$work/base" >/dev/null 2>&1 || true
    rm -rf "$work"
}
trap cleanup EXIT INT TERM

build_and_install() { # source_dir install_dir [preset]
    cmake --preset "${3:-abi}" -S "$1" -B "$work/build-$(basename "$2")" \
        -DCMAKE_INSTALL_PREFIX="$2" >"$work/configure-$(basename "$2").log" 2>&1 ||
        { cat "$work/configure-$(basename "$2").log" >&2; return 1; }
    cmake --build "$work/build-$(basename "$2")" >/dev/null
    cmake --install "$work/build-$(basename "$2")" >/dev/null
}

# Build options must not change the ABI: compare the default build with the
# build with the other options, with no suppression.
if [ "$base_ref" = "--options" ]; then
    if ! (cd "$root" && cmake --list-presets=configure 2>/dev/null) | grep -q '"abi-options"'; then
        echo "abi-check: no 'abi-options' preset, so the build options have nothing to compare."
        exit 0
    fi
    echo "abi-check: building with the default build options"
    build_and_install "$root" "$work/new" abi || exit 2
    echo "abi-check: building with the other build options"
    build_and_install "$root" "$work/options" abi-options || exit 2
    status=0
    if ! diff -r "$work/new/include" "$work/options/include"; then
        echo "abi-check: the build options change the public headers" >&2
        status=1
    fi
    libs=$(cd "$work/new" && find . -name 'lib*.so' | sort)
    if [ -z "$libs" ]; then
        echo "abi-check: no shared library was installed" >&2
        exit 2
    fi
    if [ "$libs" != "$(cd "$work/options" && find . -name 'lib*.so' | sort)" ]; then
        echo "abi-check: the build options change the list of shared libraries" >&2
        status=1
    fi
    for lib in $libs; do
        [ -e "$work/options/$lib" ] || continue
        echo "abi-check: comparing $lib"
        set +e
        abidiff --headers-dir1 "$work/new/include" --headers-dir2 "$work/options/include" \
            "$work/new/$lib" "$work/options/$lib"
        result=$?
        set -e
        if [ $((result & 3)) -ne 0 ]; then
            echo "abi-check: abidiff failed on $lib (status $result)" >&2
            exit 2
        fi
        if [ $((result & 12)) -ne 0 ]; then
            echo "abi-check: the build options change the ABI of $lib" >&2
            status=1
        else
            echo "abi-check: the build options do not change the ABI of $lib"
        fi
    done
    exit $status
fi

# Prints the version of the public header in an include directory as
# "MAJOR MINOR".
header_version() { # include_dir
    awk '$1 == "#define" && $2 ~ /_VERSION_MAJOR$/ { major = $3 }
         $1 == "#define" && $2 ~ /_VERSION_MINOR$/ { minor = $3 }
         END { print major, minor }' "$1"/*.h
}

if ! git -C "$root" worktree add --detach "$work/base" "$base_ref" >/dev/null 2>&1; then
    echo "abi-check: cannot check out '$base_ref'" >&2
    exit 2
fi

if ! grep -q '"name": "abi"' "$work/base/CMakePresets.json" 2>/dev/null; then
    echo "abi-check: '$base_ref' has no 'abi' preset, so there is no ABI baseline. Nothing to compare."
    exit 0
fi

echo "abi-check: building base ($base_ref)"
build_and_install "$work/base" "$work/old" || exit 2
echo "abi-check: building working tree"
build_and_install "$root" "$work/new" || exit 2

libs=$(cd "$work/new" && find . -name 'lib*.so' | sort)
if [ -z "$libs" ]; then
    echo "abi-check: no shared library was installed" >&2
    exit 2
fi

status=0
for lib in $libs; do
    if [ ! -e "$work/old/$lib" ]; then
        echo "abi-check: $lib is new; nothing to compare"
        continue
    fi
    echo "abi-check: comparing $lib"
    # A struct that starts with struct_size can get new members at its end
    # (docs/c-api-rules.md, rule 4): abidiff does not report that, with this
    # suppression. The suppression also hides a change to an old member of
    # such a struct, so abi-structs.py checks the old members.
    abi_old="$work/old-$(basename "$lib").abi"
    abi_new="$work/new-$(basename "$lib").abi"
    suppressions="$work/suppressions-$(basename "$lib").txt"
    abidw --headers-dir "$work/old/include" "$work/old/$lib" >"$abi_old"
    abidw --headers-dir "$work/new/include" "$work/new/$lib" >"$abi_new"
    python3 "$root/scripts/abi-structs.py" suppressions "$abi_old" >"$suppressions"
    # Full report, for the log. Added functions and types are listed here.
    abidiff --suppressions "$suppressions" --headers-dir1 "$work/old/include" \
        --headers-dir2 "$work/new/include" "$work/old/$lib" "$work/new/$lib" || true
    # Decision: any change other than an addition breaks existing hosts.
    set +e
    abidiff --no-added-syms --suppressions "$suppressions" --headers-dir1 "$work/old/include" \
        --headers-dir2 "$work/new/include" "$work/old/$lib" "$work/new/$lib" >/dev/null
    result=$?
    python3 "$root/scripts/abi-structs.py" check "$abi_old" "$abi_new"
    structs_result=$?
    set -e
    if [ "$structs_result" -eq 2 ]; then
        echo "abi-check: abi-structs.py failed on $lib" >&2
        exit 2
    fi
    if [ "$structs_result" -ne 0 ]; then
        result=$((result | 4))
    fi
    # abidiff status bits: 1 = error, 2 = usage error, 4 = ABI change,
    # 8 = incompatible ABI change.
    if [ $((result & 3)) -ne 0 ]; then
        echo "abi-check: abidiff failed on $lib (status $result)" >&2
        exit 2
    fi
    if [ $((result & 12)) -ne 0 ]; then
        echo "abi-check: BREAKING ABI change in $lib (a change other than an addition)" >&2
        status=1
    else
        echo "abi-check: no breaking ABI change in $lib"
    fi
done

for lib in $(cd "$work/old" && find . -name 'lib*.so' | sort); do
    if [ ! -e "$work/new/$lib" ]; then
        echo "abi-check: BREAKING ABI change: $lib was removed or renamed" >&2
        status=1
    fi
done

if [ $status -ne 0 ] && [ "${RAKIT_ABI_ALLOW_BREAK:-0}" = "1" ]; then
    # A break needs a new major version or, before 1.0, a new minor version.
    old_version=$(header_version "$work/old/include")
    new_version=$(header_version "$work/new/include")
    old_major=${old_version% *} old_minor=${old_version#* }
    new_major=${new_version% *} new_minor=${new_version#* }
    if [ "$new_major" != "$old_major" ] ||
        { [ "$new_major" = "0" ] && [ "$new_minor" != "$old_minor" ]; }; then
        echo "abi-check: breaking change allowed (RAKIT_ABI_ALLOW_BREAK=1)," \
            "version $old_major.$old_minor -> $new_major.$new_minor"
        status=0
    else
        echo "abi-check: a breaking change needs a new major version (before 1.0," \
            "a new minor version), but the version is still $new_major.$new_minor" >&2
    fi
fi
exit $status
