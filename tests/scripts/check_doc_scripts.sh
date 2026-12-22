#!/bin/sh
# Tests scripts/check-doc-examples.sh and scripts/check-doc-coverage.sh with
# small pages and files in a new folder.
#
#   sh tests/scripts/check_doc_scripts.sh SOURCE_DIR
#
# Exit status: 0 if all cases pass, 1 if not.
set -u

if [ $# -ne 1 ]; then
    echo "usage: $0 SOURCE_DIR" >&2
    exit 2
fi
source_dir=$(cd "$1" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT INT TERM
failures=0

# Runs a script in the work folder and checks its exit status and that its
# output has a text: expect NAME STATUS TEXT SCRIPT [ARGUMENT...].
expect() {
    name=$1
    status=$2
    text=$3
    shift 3
    output=$(cd "$work" && sh "$@" 2>&1)
    actual=$?
    if [ "$actual" -ne "$status" ]; then
        echo "FAIL $name: exit status $actual, not $status"
        echo "$output"
        failures=$((failures + 1))
    elif ! printf '%s\n' "$output" | grep -Fq -- "$text"; then
        echo "FAIL $name: no '$text' in the output"
        echo "$output"
        failures=$((failures + 1))
    else
        echo "pass $name"
    fi
}

examples=$source_dir/scripts/check-doc-examples.sh
coverage=$source_dir/scripts/check-doc-coverage.sh

# Example files: a whole file and a file with two parts.
cat >"$work/whole.c" <<'EOF'
int a;
EOF
cat >"$work/parts.c" <<'EOF'
/* doc-part: one */
int one;
/* doc-part-end */
int between;
# doc-part: two
int two;
# doc-part-end
EOF

cat >"$work/same.md" <<'EOF'
<!-- example: whole.c -->
```c
int a;
```

<!-- example: parts.c#one -->
```c
int one;
```

<!-- example: parts.c#two -->
```c
int two;
```
EOF
expect "same examples pass" 0 "3 examples are the same" "$examples" same.md

cat >"$work/different.md" <<'EOF'
<!-- example: parts.c#one -->
```c
int one;
int between;
```
EOF
expect "a different part fails" 1 "different: different.md: parts.c#one" "$examples" different.md

cat >"$work/no-part.md" <<'EOF'
<!-- example: parts.c#three -->
```c
int one;
```
EOF
expect "an unknown part fails" 1 "missing: no-part.md: parts.c#three" "$examples" no-part.md

cat >"$work/prefix.md" <<'EOF'
<!-- example: parts.c#on -->
```c
int one;
```
EOF
expect "a part name must match in full" 1 "missing: prefix.md: parts.c#on" "$examples" prefix.md

cat >"$work/open.c" <<'EOF'
/* doc-part: open */
int open;
EOF
cat >"$work/open.md" <<'EOF'
<!-- example: open.c#open -->
```c
int open;
```
EOF
expect "a part with no end fails" 1 "missing: open.md: open.c#open" "$examples" open.md

cat >"$work/no-file.md" <<'EOF'
<!-- example: gone.c -->
```c
int a;
```
EOF
expect "a missing file fails" 1 "missing: no-file.md: gone.c" "$examples" no-file.md

: >"$work/empty.c"
cat >"$work/empty.md" <<'EOF'
<!-- example: empty.c -->
```c
```
EOF
expect "an empty block matches an empty file" 0 "1 examples are the same" "$examples" empty.md

cat >"$work/bad-space.md" <<'EOF'
<!-- example: whole.c --> 
```c
int b;
```
EOF
expect "a marker with a space at the end fails" 1 "bad marker: bad-space.md:1" "$examples" bad-space.md

cat >"$work/bad-form.md" <<'EOF'
<!--example: whole.c-->
```c
int b;
```
EOF
expect "a marker of another form fails" 1 "bad marker: bad-form.md:1" "$examples" bad-form.md

cat >"$work/no-block.md" <<'EOF'
<!-- example: whole.c -->

```c
int b;
```
EOF
expect "a marker with no block on the next line fails" 1 "bad marker: no-block.md:1" "$examples" no-block.md

cat >"$work/marker-in-block.md" <<'EOF'
<!-- example: whole.c -->
```markdown
<!-- example: gone.c -->
```
EOF
expect "a marker inside a block is part of the block" 1 "different: marker-in-block.md: whole.c" "$examples" marker-in-block.md

# A small library for the coverage check.
mkdir -p "$work/include" "$work/docs" "$work/src/data"
cat >"$work/include/lib.h" <<'EOF'
RKAU_API rkau_result rkau_first(int a);
RKAU_DESKTOP_API rkau_result rkau_desktop_second(const char* path,
                                                 size_t length);
/* rkau_not_declared(void) is in a comment. */
EOF
cat >"$work/src/data/event_reader.cpp" <<'EOF'
if (key->key == "volume_db") { warn("the second value is not used"); }
EOF
cat >"$work/src/data/music_reader.cpp" <<'EOF'
if (key->key == "bars" || key->key == "volume_db") {}
EOF
cat >"$work/src/data/sound_keys.cpp" <<'EOF'
if (load == "stream") {}
EOF
cat >"$work/src/data/mix_reader.cpp" <<'EOF'
if (key->key == "parent" || mode == "both") {}
EOF
cat >"$work/docs/c-api.md" <<'EOF'
Use `rkau_first` and `rkau_desktop_second`.
EOF
cat >"$work/docs/event-files.md" <<'EOF'
The keys `volume_db`, `bars` and `stream`.
EOF
cat >"$work/docs/mix-files.md" <<'EOF'
The key `parent`.
EOF
expect "full docs pass" 0 "the docs have all 6 names" "$coverage"

cat >"$work/docs/c-api.md" <<'EOF'
Use `rkau_first` and rkau_desktop_second without backticks.
EOF
expect "a function not in backticks fails" 1 "not in docs/c-api.md: rkau_desktop_second" "$coverage"

cat >"$work/docs/c-api.md" <<'EOF'
Use `rkau_first` and `rkau_desktop_second`.
EOF
cat >"$work/docs/event-files.md" <<'EOF'
The keys `volume_db` and `stream`.
EOF
expect "a missing music key fails" 1 "not in docs/event-files.md: bars" "$coverage"

cat >"$work/docs/event-files.md" <<'EOF'
The keys `volume_db`, `bars` and `stream`.
EOF
cat >"$work/docs/mix-files.md" <<'EOF'
The key `parents`.
EOF
expect "a missing key fails" 1 "not in docs/mix-files.md: parent" "$coverage"

rm "$work/docs/mix-files.md"
expect "a missing page is a usage error" 2 "no docs/mix-files.md" "$coverage"

if [ "$failures" -gt 0 ]; then
    echo "$failures cases failed"
    exit 1
fi
echo "all cases passed"
