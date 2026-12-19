#!/bin/sh
# Checks that the code examples of a docs page are the same as the files
# that the tests compile.
#
#   scripts/check-doc-examples.sh PAGE...
#
# Run it in the root folder of the library. In a page, a line
#
#   <!-- example: PATH -->
#
# names a file, from the root folder, and the fenced code block right after
# it must have the same lines as the file. The script prints
# "different: PAGE: PATH" or "missing: PAGE: PATH" for each example that is
# not the same.
#
# Exit status: 0 when all examples are the same, 1 when not, 2 on a usage
# error.
set -eu

if [ $# -eq 0 ]; then
    echo "usage: $0 PAGE..." >&2
    exit 2
fi
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT HUP INT TERM

differences=0
examples=0
for page in "$@"; do
    if [ ! -f "$page" ]; then
        echo "check-doc-examples: no $page" >&2
        exit 2
    fi
    # Writes each example block to a numbered file, and its path to a list.
    awk -v work="$work" '
        /^<!-- example: .* -->$/ {
            path = $0
            sub(/^<!-- example: /, "", path)
            sub(/ -->$/, "", path)
            count += 1
            print path > (work "/list")
            wanted = 1
            next
        }
        wanted && /^```/ && !inside { inside = 1; next }
        inside && /^```$/ { inside = 0; wanted = 0; next }
        inside { print > (work "/" count ".block") }
    ' "$page"
    if [ ! -f "$work/list" ]; then
        continue
    fi
    number=0
    while IFS= read -r path; do
        number=$((number + 1))
        examples=$((examples + 1))
        if [ ! -f "$path" ]; then
            echo "missing: $page: $path"
            differences=$((differences + 1))
        elif ! cmp -s "$path" "$work/$number.block"; then
            echo "different: $page: $path"
            differences=$((differences + 1))
        fi
    done < "$work/list"
    rm -f "$work"/*
done

if [ "$differences" -gt 0 ]; then
    exit 1
fi
echo "check-doc-examples: $examples examples are the same as their files"
