#!/bin/sh
# Tests scripts/check-family-files.sh with a small library and template.
#
#   sh tests/scripts/check_family_files.sh SOURCE_DIR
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

# A library with a copy of the script, and a template with the same files.
library="$work/library"
template="$work/template"
mkdir -p "$library/scripts" "$library/tests" "$template/scripts" "$template/tests"
cp "$source_dir/scripts/check-family-files.sh" "$library/scripts/"
printf '# Family files\n\n.clang-format\ntests/a.cpp\n' >"$template/scripts/family-files.txt"
for folder in "$library" "$template"; do
    echo 'BasedOnStyle: LLVM' >"$folder/.clang-format"
    echo 'int a;' >"$folder/tests/a.cpp"
done

# Runs the script and checks its exit status and its standard output.
#   expect NAME STATUS EXPECTED_OUTPUT ARGUMENTS...
expect() {
    name=$1
    expected_status=$2
    expected_output=$3
    shift 3
    output=$(cd "$library" && sh scripts/check-family-files.sh "$@" 2>"$work/errors")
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

expect "same files" 0 "check-family-files: all family files are the same as in the template" \
    "$template"

echo 'int b;' >"$library/tests/a.cpp"
expect "a different file" 1 "different: tests/a.cpp" "$template"
echo 'int a;' >"$library/tests/a.cpp"

# A file only in the list of the template is a new family file that the
# library does not have yet.
echo 'void f();' >"$template/tests/b.hpp"
printf 'tests/b.hpp\n' >>"$template/scripts/family-files.txt"
expect "a new family file of the template" 1 "missing: tests/b.hpp" "$template"

# A file in the list that the template does not have is not the same.
rm "$template/tests/b.hpp"
echo 'void f();' >"$library/tests/b.hpp"
expect "a family file that the template does not have" 1 "different: tests/b.hpp" "$template"

# The last line of the list can have no line end.
printf '.clang-format\ntests/a.cpp' >"$template/scripts/family-files.txt"
echo 'BasedOnStyle: Google' >"$template/.clang-format"
echo 'int c;' >"$template/tests/a.cpp"
expect "a list with no line end at the end" 1 "different: .clang-format
different: tests/a.cpp" "$template"

# Spaces around a path, a CR line end and an indented comment do not count.
printf '# Family files\r\n  # an indented comment\n .clang-format \r\n\ttests/a.cpp\t\n' \
    >"$template/scripts/family-files.txt"
echo 'BasedOnStyle: Google' >"$library/.clang-format"
echo 'int c;' >"$library/tests/a.cpp"
expect "spaces, CR line ends and indented comments" 0 \
    "check-family-files: all family files are the same as in the template" "$template"

# The script compares the library in the current folder, also when it is the
# copy of the template: it must not compare the template with itself.
echo 'int d;' >"$library/tests/a.cpp"
command cp "$library/scripts/check-family-files.sh" "$template/scripts/"
output=$(cd "$library" && sh "$template/scripts/check-family-files.sh" "$template" 2>/dev/null)
status=$?
if [ "$status" -ne 1 ] || [ "$output" != "different: tests/a.cpp" ]; then
    echo "FAILED: the copy of the template compares the wrong library: status $status" >&2
    printf '%s\n' "$output" | sed 's/^/    /' >&2
    failures=$((failures + 1))
fi
echo 'int c;' >"$library/tests/a.cpp"

# A path out of the repository, and a list with no path, are errors.
printf '../library/tests/a.cpp\n' >"$template/scripts/family-files.txt"
expect "a path with .." 2 "" "$template"
printf '# Only a comment\n' >"$template/scripts/family-files.txt"
expect "a list with no path" 2 "" "$template"
(cd "$work" && sh "$library/scripts/check-family-files.sh" "$template") >/dev/null 2>&1
status=$?
if [ "$status" -ne 2 ]; then
    echo "FAILED: outside the root of a library: exit status $status, expected 2" >&2
    failures=$((failures + 1))
fi

# Usage errors.
expect "no template" 2 ""
expect "too many arguments" 2 "" "$template" extra
expect "a template with no list" 2 "" "$work"

if [ "$failures" -ne 0 ]; then
    echo "$failures case(s) failed" >&2
    exit 1
fi
echo "all family file cases passed"
