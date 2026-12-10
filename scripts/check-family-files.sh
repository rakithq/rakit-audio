#!/bin/sh
# Compares the family files of this library with a checkout of the template
# (the family files ADR in docs/adr).
#
#   scripts/check-family-files.sh TEMPLATE
#
# Run it in the root folder of the library: the script compares the library
# in the current folder, also when it is the copy of the script in the
# template. TEMPLATE is a folder with a checkout of rakit-template. The list
# of family files is scripts/family-files.txt of the template, so a new
# family file of the template shows as missing here. For each file that is not the same, the
# script prints "different: PATH" or "missing: PATH". To fix a difference,
# copy the file of the template, or put the change into the template first.
#
# In the list, spaces at the start and the end of a line do not count, and a
# line that starts with # is a comment. A path must not contain "..".
#
# Exit status: 0 when all family files are the same, 1 when not, 2 on a
# usage error or a bad list.
set -eu

if [ $# -ne 1 ]; then
    echo "usage: $0 TEMPLATE" >&2
    exit 2
fi
template=$1
list="$template/scripts/family-files.txt"
if [ ! -f "$list" ]; then
    echo "check-family-files: no $list" >&2
    exit 2
fi
root=$(pwd)
if [ ! -f "$root/scripts/check-family-files.sh" ]; then
    echo "check-family-files: run the script in the root folder of the library" >&2
    exit 2
fi
cr=$(printf '\r')

differences=0
paths=0
# The default IFS removes the spaces and tabs at the start and the end.
while read -r path || [ -n "$path" ]; do
    path=${path%"$cr"}
    path=${path%"${path##*[! 	]}"}
    case "$path" in
        "" | "#"*) continue ;;
        .. | ../* | */.. | */../*)
            echo "check-family-files: a path in $list contains \"..\": $path" >&2
            exit 2
            ;;
    esac
    paths=$((paths + 1))
    if [ ! -f "$root/$path" ]; then
        echo "missing: $path"
        differences=$((differences + 1))
    elif [ ! -f "$template/$path" ] || ! cmp -s "$template/$path" "$root/$path"; then
        echo "different: $path"
        differences=$((differences + 1))
    fi
done <"$list"
if [ "$paths" -eq 0 ]; then
    echo "check-family-files: $list has no path" >&2
    exit 2
fi

if [ "$differences" -ne 0 ]; then
    echo "check-family-files: $differences family file(s) are not the same as in the template" >&2
    exit 1
fi
echo "check-family-files: all family files are the same as in the template"
