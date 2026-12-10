#!/bin/sh
# Makes the CHANGELOG.md section of a release from the Conventional Commit
# messages since the last tag (the semantic versioning ADR in docs/adr,
# point 7).
#
#   scripts/changelog.sh [--write] VERSION [DATE]
#
# Reads the commits that HEAD has and the last version tag (vX.Y.Z) does not
# have, or all commits when there is no version tag. A merge commit does not
# count, but the commits that it merges do. The script stops when a version
# tag is not in HEAD, because then the changelog shows a release again.
#
# The groups of the section:
# - "Breaking changes": a commit with `!` before the colon, or with a
#   `BREAKING CHANGE:` or `BREAKING-CHANGE:` footer.
# - "Features": `feat`.
# - "Fixes": `fix` and `perf`.
# Other types do not go in. Subjects that are not Conventional Commits do not
# go in.
#
# A `(#N)` at the end of a subject becomes a link to pull request N when the
# `origin` remote is on GitHub. Markdown shows the scope and the subject as
# they are: the script puts a backslash before *, _, <, \ and a lone `
# outside `code`. It shows each "@name" as code, so that GitHub does not
# mention a user in the release text.
#
# Without --write, the script writes the section to standard output. With
# --write, it puts the section into the CHANGELOG.md file of the repository.
# The section goes above the newest section. The script makes the file when
# it does not exist, with a link to docs/adr/NNNN-semantic-versioning.md.
#
# VERSION is X.Y.Z without a "v". DATE is YYYY-MM-DD. The default date is
# today in UTC.
#
# Exit status: 0 on success, 1 if CHANGELOG.md already has a section for
# VERSION, 2 on a usage or tool error, or when a version tag is not in HEAD.
#
# Needs: git, awk.
set -eu

usage() {
    echo "usage: $0 [--write] VERSION [DATE]" >&2
    exit 2
}

write=0
if [ $# -gt 0 ] && [ "$1" = "--write" ]; then
    write=1
    shift
fi
if [ $# -lt 1 ] || [ $# -gt 2 ]; then
    usage
fi
version=$1
date=${2:-$(date -u +%Y-%m-%d)}
if ! printf '%s\n' "$version" | grep -Eq '^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$'; then
    echo "changelog: '$version' is not a version X.Y.Z" >&2
    usage
fi
if ! printf '%s\n' "$date" | grep -Eq '^[0-9]{4}-[0-9]{2}-[0-9]{2}$'; then
    echo "changelog: '$date' is not a date YYYY-MM-DD" >&2
    usage
fi

if ! root=$(git rev-parse --show-toplevel 2>/dev/null); then
    echo "changelog: not in a git repository" >&2
    exit 2
fi

# A pre-release tag (vX.Y.Z-rc1) is not a release.
last_tag=$(git -C "$root" describe --tags --abbrev=0 \
    --match 'v[0-9]*.[0-9]*.[0-9]*' --exclude '*-*' HEAD 2>/dev/null || true)
unmerged=$(git -C "$root" tag -l --no-merged HEAD 'v[0-9]*.[0-9]*.[0-9]*' | grep -v -e - || true)
if [ -n "$unmerged" ]; then
    echo "changelog: HEAD does not contain the version tag(s):" $unmerged >&2
    echo "changelog: merge main into this branch with a merge commit first" >&2
    exit 2
fi
if [ -n "$last_tag" ]; then
    range="$last_tag..HEAD"
else
    range=HEAD
fi

remote=$(git -C "$root" remote get-url origin 2>/dev/null || true)
case $remote in
git@github.com:*) repo_url="https://github.com/${remote#git@github.com:}" ;;
ssh://git@github.com/*) repo_url="https://github.com/${remote#ssh://git@github.com/}" ;;
https://github.com/*) repo_url=$remote ;;
*) repo_url= ;;
esac
repo_url=${repo_url%/}
repo_url=${repo_url%.git}

# Each commit is "SUBJECT<US>BODY<RS>". The awk program sorts the subjects
# into the three groups and writes the section.
section=$(git -C "$root" log --no-merges --topo-order --format='%s%x1f%b%x1e' "$range" |
    awk -v version="$version" -v date="$date" -v repo="$repo_url" '
    BEGIN {
        RS = "\036"
        FS = "\037"
    }
    {
        subject = $1
        body = $2
        sub(/^\n+/, "", subject)
        if (!match(subject, /^[a-z]+(\([^()]+\))?!?: /)) {
            next
        }
        head = substr(subject, 1, RLENGTH - 2)
        text = substr(subject, RLENGTH + 1)
        if (text == "") {
            next
        }
        breaking = 0
        if (substr(head, length(head)) == "!") {
            breaking = 1
            head = substr(head, 1, length(head) - 1)
        }
        scope = ""
        type = head
        open = index(head, "(")
        if (open > 0) {
            type = substr(head, 1, open - 1)
            scope = substr(head, open + 1, length(head) - open - 1)
        }
        # The same pattern as the break check of the ABI job in CI.
        count = split(body, lines, "\n")
        for (i = 1; i <= count; i++) {
            if (lines[i] ~ /^BREAKING[ -]CHANGE:/) {
                breaking = 1
            }
        }
        text = escape(text)
        scope = escape(scope)
        if (repo != "" && match(text, / \(#[0-9]+\)$/)) {
            number = substr(text, RSTART + 3, RLENGTH - 4)
            text = substr(text, 1, RSTART - 1) " ([#" number "](" repo "/pull/" number "))"
        }
        line = "- " (scope != "" ? "**" scope ":** " : "") text
        if (breaking) {
            breaks[++break_count] = line
        } else if (type == "feat") {
            features[++feature_count] = line
        } else if (type == "fix" || type == "perf") {
            fixes[++fix_count] = line
        }
    }
    # Markdown must show *, _, < and \ as text, but not in `code`. A lone `
    # at the end does not start code, so it is text too.
    function escape(text,    parts, pieces, i, result) {
        parts = split(text, pieces, "`")
        result = ""
        for (i = 1; i <= parts; i++) {
            if (i % 2 == 1 || i == parts) {
                gsub(/[\\*_<`]/, "\\\\&", pieces[i])
                pieces[i] = code_names(pieces[i])
            }
            if (i > 1) {
                result = result (i == parts && i % 2 == 0 ? "\\`" : "`")
            }
            result = result pieces[i]
        }
        return result
    }
    # GitHub makes "@name" a mention of a user in a release text, and the
    # user gets a notification. Show each "@name" as code. "a@b" is not a
    # mention.
    function code_names(text,    result, start) {
        result = ""
        while (match(text, /@[A-Za-z0-9][A-Za-z0-9-]*/)) {
            start = substr(text, RSTART - 1, 1)
            if (RSTART > 1 && start ~ /[A-Za-z0-9]/) {
                result = result substr(text, 1, RSTART + RLENGTH - 1)
            } else {
                result = result substr(text, 1, RSTART - 1) "`" substr(text, RSTART, RLENGTH) "`"
            }
            text = substr(text, RSTART + RLENGTH)
        }
        return result text
    }
    function group(title, lines, count,    i) {
        if (count == 0) {
            return
        }
        printf "\n### %s\n\n", title
        for (i = 1; i <= count; i++) {
            print lines[i]
        }
    }
    END {
        printf "## %s (%s)\n", version, date
        if (break_count + feature_count + fix_count == 0) {
            printf "\nNo breaking changes, features or fixes.\n"
        }
        group("Breaking changes", breaks, break_count)
        group("Features", features, feature_count)
        group("Fixes", fixes, fix_count)
    }')

if [ "$write" -eq 0 ]; then
    printf '%s\n' "$section"
    exit 0
fi

file="$root/CHANGELOG.md"
if [ ! -f "$file" ]; then
    # Each library gives the ADR its own number.
    adr=docs/adr
    for path in "$root"/docs/adr/[0-9][0-9][0-9][0-9]-semantic-versioning.md; do
        if [ -f "$path" ]; then
            adr=${path#"$root"/}
        fi
    done
    {
        echo "# Changelog"
        echo
        echo "The changes in each release. The rules for the version numbers are in"
        echo "$adr."
    } >"$file"
fi
if awk -v heading="## $version (" 'index($0, heading) == 1 { found = 1 } END { exit !found }' "$file"; then
    echo "changelog: $file already has a section for $version" >&2
    exit 1
fi
# The section goes above the first "## " line, or at the end of the file.
temp="$file.new"
SECTION=$section awk '
    !done && /^## / {
        print ENVIRON["SECTION"]
        print ""
        done = 1
    }
    { print }
    END {
        if (!done) {
            print ""
            print ENVIRON["SECTION"]
        }
    }' "$file" >"$temp"
mv "$temp" "$file"
