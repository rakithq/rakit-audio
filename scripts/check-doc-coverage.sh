#!/bin/sh
# Checks that the user docs name each public C function and each TOML key.
#
#   scripts/check-doc-coverage.sh
#
# Run it in the root folder of the library.
#
# - Each function that a public header in include/ declares (a line that
#   starts with the export macro of the header, for example RKAU_API) must
#   be in docs/c-api.md, in backticks: `rkau_context_create`.
# - Each word in quotes in the readers of an event file
#   (src/data/event_reader.cpp, music_reader.cpp and sound_keys.cpp) must be
#   in docs/event-files.md, and each one in the mix reader
#   (src/data/mix_reader.cpp) in docs/mix-files.md, in backticks. These are
#   the keys of the files and the words that their values can be, for
#   example `volume_db` and `stop_quietest`. The words of the IGNORED list
#   are not names of the files, for example words of a message.
#
# The script prints "not in PAGE: NAME" for each name that a page does not
# have.
#
# Exit status: 0 when the pages have all names, 1 when not, 2 when a file is
# missing.
set -eu

IGNORED="both event second section"
EVENT_READERS="src/data/event_reader.cpp src/data/music_reader.cpp src/data/sound_keys.cpp"

for file in docs/c-api.md docs/event-files.md docs/mix-files.md \
    $EVENT_READERS src/data/mix_reader.cpp; do
    if [ ! -f "$file" ]; then
        echo "check-doc-coverage: no $file" >&2
        exit 2
    fi
done

missing=0
names=0

# Prints the names in NAMES (one on each line) that PAGE does not have in
# backticks, and counts them.
check_page() {
    page=$1
    shift
    for name in "$@"; do
        names=$((names + 1))
        if ! grep -Fq "\`$name\`" "$page"; then
            echo "not in $page: $name"
            missing=$((missing + 1))
        fi
    done
}

functions=$(sed -n 's/^RKAU_[A-Z0-9_]*API[^(]*[ *]\(rkau_[a-z0-9_]*\)(.*/\1/p' include/*.h | sort -u)
if [ -z "$functions" ]; then
    echo "check-doc-coverage: no functions in include/" >&2
    exit 2
fi
# shellcheck disable=SC2086 # one name on each line, no spaces
check_page docs/c-api.md $functions

# Prints the words in quotes of the readers, without the IGNORED words.
reader_words() {
    grep -oh '"[a-z][a-z0-9_]*"' "$@" | tr -d '"' | sort -u | while IFS= read -r word; do
        case " $IGNORED " in
        *" $word "*) ;;
        *) echo "$word" ;;
        esac
    done
}

# shellcheck disable=SC2046 # one name on each line, no spaces
check_page docs/event-files.md $(reader_words $EVENT_READERS)
# shellcheck disable=SC2046
check_page docs/mix-files.md $(reader_words src/data/mix_reader.cpp)

if [ "$missing" -gt 0 ]; then
    exit 1
fi
echo "check-doc-coverage: the docs have all $names names"
