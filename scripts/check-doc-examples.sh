#!/bin/sh
# Checks that the code examples of a docs page are the same as the files
# that the tests compile, run or load.
#
#   scripts/check-doc-examples.sh PAGE...
#
# Run it in the root folder of the library. In a page, a line
#
#   <!-- example: PATH -->
#
# names a file, from the root folder, and the fenced code block right after
# it must have the same lines as the file. A line
#
#   <!-- example: PATH#NAME -->
#
# names a part of the file: the lines between a line that contains
# "doc-part: NAME" and the next line that contains "doc-part-end". The two
# marker lines are not in the part, so they can be comments of any language,
# for example "/* doc-part: create */" or "# doc-part-end". The script prints
# "different: PAGE: PATH" or "missing: PAGE: PATH" for each example that is
# not the same, and "missing" also for a part that the file does not have.
# It prints "bad marker: PAGE:LINE" for a line with "<!-- example" in
# another form, and for a marker with no code block on the next line.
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
    # A marker with another form, or with no code block on the next line,
    # goes to the list of bad markers, so that no example is lost.
    awk -v work="$work" '
        wanted {
            wanted = 0
            if (/^```/) { inside = 1; next }
            print marker ": no code block after the marker" > (work "/bad")
        }
        !inside && /^<!-- example: [^ ]+ -->$/ {
            path = $0
            sub(/^<!-- example: /, "", path)
            sub(/ -->$/, "", path)
            count += 1
            print path > (work "/list")
            wanted = 1
            marker = FNR
            next
        }
        !inside && /<!-- *example/ {
            print FNR ": " $0 > (work "/bad")
            next
        }
        inside && /^```$/ { inside = 0; next }
        inside { print > (work "/" count ".block") }
        END { if (wanted) print marker ": no code block after the marker" > (work "/bad") }
    ' "$page"
    if [ -f "$work/bad" ]; then
        while IFS= read -r bad; do
            echo "bad marker: $page:$bad"
            differences=$((differences + 1))
        done <"$work/bad"
        rm -f "$work/bad"
    fi
    if [ ! -f "$work/list" ]; then
        continue
    fi
    number=0
    while IFS= read -r example; do
        number=$((number + 1))
        examples=$((examples + 1))
        # An empty block gives no file: compare with an empty file then.
        if [ ! -f "$work/$number.block" ]; then
            : >"$work/$number.block"
        fi
        path=${example%%#*}
        part=""
        if [ "$path" != "$example" ]; then
            part=${example#*#}
        fi
        if [ ! -f "$path" ]; then
            echo "missing: $page: $example"
            differences=$((differences + 1))
            continue
        fi
        if [ -z "$part" ]; then
            if ! cmp -s "$path" "$work/$number.block"; then
                echo "different: $page: $example"
                differences=$((differences + 1))
            fi
            continue
        fi
        # Writes the lines of the part, and exits with 1 when the file has
        # no such part or the part has no end.
        if ! awk -v part="$part" -v out="$work/$number.part" '
            BEGIN { state = 0; printf "" > out }
            state == 0 {
                at = index($0, "doc-part: ")
                if (at > 0) {
                    name = substr($0, at + 10)
                    sub(/[ \t]*(\*\/)?[ \t]*$/, "", name)
                    if (name == part) { state = 1 }
                }
                next
            }
            state == 1 && index($0, "doc-part-end") > 0 { state = 2; exit }
            state == 1 { print > out }
            END { exit state == 2 ? 0 : 1 }
        ' "$path"; then
            echo "missing: $page: $example"
            differences=$((differences + 1))
        elif ! cmp -s "$work/$number.part" "$work/$number.block"; then
            echo "different: $page: $example"
            differences=$((differences + 1))
        fi
    done <"$work/list"
    rm -f "$work"/*
done

if [ "$differences" -gt 0 ]; then
    exit 1
fi
echo "check-doc-examples: $examples examples are the same as their files"
