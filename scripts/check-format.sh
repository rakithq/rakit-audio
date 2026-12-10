#!/bin/sh
# Checks that clang-format does not change any C or C++ file in the
# repository.
#
#   scripts/check-format.sh
#
# Exit status: 0 if all files are formatted, 1 if a file is not, 2 on a tool
# error. To format a file, run "clang-format -i FILE".
#
# Needs: git, and clang-format at the version in scripts/tools-requirements.txt.
set -eu

root=$(git rev-parse --show-toplevel)
cd "$root"

if ! command -v clang-format >/dev/null 2>&1; then
    echo "check-format: 'clang-format' not found (see scripts/tools-requirements.txt)" >&2
    exit 2
fi
expected=$(sed -n 's/^clang-format==//p' scripts/tools-requirements.txt)
actual=$(clang-format --version | sed -n 's/.*version \([0-9.]*\).*/\1/p')
if [ "$actual" != "$expected" ]; then
    echo "check-format: clang-format $actual found, but CI uses $expected" \
        "(see scripts/tools-requirements.txt)" >&2
    exit 2
fi

if ! git ls-files -z '*.c' '*.h' '*.cpp' '*.hpp' | xargs -0 clang-format --dry-run --Werror; then
    echo "check-format: some files are not formatted" >&2
    exit 1
fi
echo "check-format: all files are formatted"
