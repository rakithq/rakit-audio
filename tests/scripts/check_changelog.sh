#!/bin/sh
# Tests scripts/changelog.sh on a new git repository with fixed commit
# messages.
#
#   sh tests/scripts/check_changelog.sh SOURCE_DIR
#
# Exit status: 0 if all cases pass, 1 if not.
set -u

if [ $# -ne 1 ]; then
    echo "usage: $0 SOURCE_DIR" >&2
    exit 2
fi
script="$(cd "$1" && pwd)/scripts/changelog.sh"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT INT TERM
failures=0

# The test must not depend on the git configuration of the user.
export GIT_CONFIG_NOSYSTEM=1
export GIT_CONFIG_GLOBAL=/dev/null
# Git must not find a repository above the temporary folder.
export GIT_CEILING_DIRECTORIES="$(dirname "$work")"
export GIT_AUTHOR_NAME=Test GIT_AUTHOR_EMAIL=test@example.com
export GIT_COMMITTER_NAME=Test GIT_COMMITTER_EMAIL=test@example.com

repo="$work/repo"
git init -q "$repo"
git -C "$repo" checkout -q -b develop
time=1700000000

# Makes an empty commit with the given message. Each commit is one second
# after the one before it, so that the order of the log is fixed.
#   commit MESSAGE
commit() {
    time=$((time + 1))
    GIT_AUTHOR_DATE="@$time +0000" GIT_COMMITTER_DATE="@$time +0000" \
        git -C "$repo" commit -q --allow-empty -m "$1"
}

# Runs the script in the repository and compares its output and exit status.
#   expect NAME STATUS EXPECTED_FILE ARGUMENTS...
expect() {
    name=$1
    expected_status=$2
    expected_file=$3
    shift 3
    (cd "$repo" && sh "$script" "$@") >"$work/output" 2>"$work/errors"
    status=$?
    if [ "$status" -ne "$expected_status" ]; then
        echo "FAILED: $name: exit status $status, expected $expected_status" >&2
        sed 's/^/    /' "$work/errors" >&2
        failures=$((failures + 1))
    elif [ -n "$expected_file" ] && ! diff -u "$expected_file" "$work/output" >"$work/diff"; then
        echo "FAILED: $name: wrong output" >&2
        sed 's/^/    /' "$work/diff" >&2
        failures=$((failures + 1))
    fi
}

# Compares a file in the repository with the expected text.
#   expect_file NAME FILE EXPECTED_FILE
expect_file() {
    if ! diff -u "$3" "$repo/$2" >"$work/diff"; then
        echo "FAILED: $1: wrong $2" >&2
        sed 's/^/    /' "$work/diff" >&2
        failures=$((failures + 1))
    fi
}

commit "Initial commit"
commit "feat(ui): make and destroy a context"
commit "fix(build): put the minor version in the soname"
commit "ci: run all jobs on pull requests"
commit "docs: add a README"
commit "test: check the packed bits of a version"
commit "refactor(ui): apply coding conventions"
commit "style(test): format the TEST_CASE macro"
commit "chore: update a file"
commit "Feat(ui): a type in capital letters is not a Conventional Commit"
commit "feat(ui) no colon is not a Conventional Commit"
commit "feat: no scope"
commit "perf(ui): update only what changed (#31)"

# An old merge commit, as GitHub made before the repository used squash
# merges. The merge commit does not count, but the commit that it merges
# does.
git -C "$repo" checkout -q -b feature/base
commit "feat(ui): load an HTML document (#2)"
git -C "$repo" checkout -q develop
commit "fix(test): fail a run with no test case"
time=$((time + 1))
GIT_AUTHOR_DATE="@$time +0000" GIT_COMMITTER_DATE="@$time +0000" \
    git -C "$repo" merge -q --no-ff -m "Merge pull request #2 from example/feature/base" feature/base

commit "feat(ui)!: remove the old draw call (#40)"
commit "fix(ui): round box edges as Chrome does

BREAKING CHANGE: the draw list of a round box changes."
commit "fix(ui): a footer in the middle of a line does not count

The text says that this is no BREAKING CHANGE: it is a fix."
commit "fix(ui): change the order of the draw commands

BREAKING-CHANGE: the hyphen form of the footer counts too."
commit "fix(ui): change the size of the draw commands

BREAKING CHANGE:a footer with no space after the colon counts too."
commit "refactor(ui)!: rename the draw list fields"
commit "feat(text): read the scope (a: b) to the first closing parenthesis"
commit 'fix(test): show __LINE__, *a*, <slot> and \n as text, but not `a_b <c>`'
commit 'fix(*_x): escape the scope, and the text after a lone ` such as _a_'
commit 'feat(ui): show @media and @font-face as code, but not a@b or `@c`'

# Without a tag and without a GitHub remote: all commits, and no links.
cat >"$work/all.md" <<'EOF'
## 0.1.0 (2026-12-09)

### Breaking changes

- **ui:** rename the draw list fields
- **ui:** change the size of the draw commands
- **ui:** change the order of the draw commands
- **ui:** round box edges as Chrome does
- **ui:** remove the old draw call (#40)

### Features

- **ui:** show `@media` and `@font-face` as code, but not a@b or `@c`
- **text:** read the scope (a: b) to the first closing parenthesis
- **ui:** load an HTML document (#2)
- no scope
- **ui:** make and destroy a context

### Fixes

- **\*\_x:** escape the scope, and the text after a lone \` such as \_a\_
- **test:** show \_\_LINE\_\_, \*a\*, \<slot> and \\n as text, but not `a_b <c>`
- **ui:** a footer in the middle of a line does not count
- **test:** fail a run with no test case
- **ui:** update only what changed (#31)
- **build:** put the minor version in the soname
EOF
expect "all commits without a tag" 0 "$work/all.md" 0.1.0 2026-12-09

# A GitHub remote turns pull request numbers into links. Each form of the
# remote URL gives the same link.
sed -e 's|(#40)$|([#40](https://github.com/example/lib/pull/40))|' \
    -e 's|(#2)$|([#2](https://github.com/example/lib/pull/2))|' \
    -e 's|(#31)$|([#31](https://github.com/example/lib/pull/31))|' \
    "$work/all.md" >"$work/links.md"
git -C "$repo" remote add origin git@github.com:example/lib.git
expect "links from an SSH remote" 0 "$work/links.md" 0.1.0 2026-12-09
for url in https://github.com/example/lib.git https://github.com/example/lib \
    https://github.com/example/lib/ ssh://git@github.com/example/lib.git; do
    git -C "$repo" remote set-url origin "$url"
    expect "links from $url" 0 "$work/links.md" 0.1.0 2026-12-09
done
git -C "$repo" remote set-url origin https://gitlab.com/example/lib.git
expect "no links from a remote that is not on GitHub" 0 "$work/all.md" 0.1.0 2026-12-09
git -C "$repo" remote remove origin

# The default date is today in UTC. A run at midnight can see two dates, so
# the case runs again when the date changed during the run.
for attempt in 1 2; do
    today=$(date -u +%Y-%m-%d)
    sed "1s/.*/## 0.1.0 ($today)/" "$work/all.md" >"$work/today.md"
    failures_before=$failures
    expect "default date" 0 "$work/today.md" 0.1.0
    if [ "$today" = "$(date -u +%Y-%m-%d)" ] || [ "$attempt" -eq 2 ]; then
        break
    fi
    failures=$failures_before
done

# After a tag: only the commits that the tag does not have. A tag that is not
# a version, or a pre-release tag, does not count.
git -C "$repo" tag -a v0.1.0 -m "Version 0.1.0"
commit "feat(ui): add a slider"
git -C "$repo" tag not-a-version
git -C "$repo" tag -a v0.2.0-rc1 -m "Version 0.2.0-rc1"
commit "fix(ui): keep the focus after a reload (#41)"
commit "ci: scan the code"
cat >"$work/after-tag.md" <<'EOF'
## 0.2.0 (2026-12-20)

### Features

- **ui:** add a slider

### Fixes

- **ui:** keep the focus after a reload (#41)
EOF
expect "commits after the last tag" 0 "$work/after-tag.md" 0.2.0 2026-12-20

# A version tag that HEAD does not contain stops the script: main was not
# merged back into develop (or the merge was a squash), and the changelog
# would show the last release again.
git -C "$repo" checkout -q -b main v0.1.0
commit "fix(ui): a fix on main only"
git -C "$repo" tag -a v0.1.1 -m "Version 0.1.1"
git -C "$repo" checkout -q develop
expect "a version tag that HEAD does not contain" 2 "" 0.2.0 2026-12-20
git -C "$repo" merge -q --no-ff -m "Merge branch 'main' into develop" main
cat >"$work/after-merge.md" <<'EOF'
## 0.2.0 (2026-12-20)

### Features

- **ui:** add a slider

### Fixes

- **ui:** keep the focus after a reload (#41)
EOF
expect "after the merge of the tag" 0 "$work/after-merge.md" 0.2.0 2026-12-20

# A lightweight tag counts too.
git -C "$repo" tag v0.2.0
commit "docs: fix a typo"
cat >"$work/empty.md" <<'EOF'
## 0.2.1 (2026-12-21)

No breaking changes, features or fixes.
EOF
expect "no changelog lines" 0 "$work/empty.md" 0.2.1 2026-12-21

# --write makes CHANGELOG.md with a link to the semantic versioning ADR of the
# library, puts each new section above the newest one, and refuses a version
# that already has a section.
mkdir -p "$repo/docs/adr"
echo '# Semantic versioning' >"$repo/docs/adr/0042-semantic-versioning.md"
cat >"$work/changelog-1.md" <<'EOF'
# Changelog

The changes in each release. The rules for the version numbers are in
docs/adr/0042-semantic-versioning.md.

## 0.2.1 (2026-12-21)

No breaking changes, features or fixes.
EOF
expect "write a new file" 0 "" --write 0.2.1 2026-12-21
expect_file "write a new file" CHANGELOG.md "$work/changelog-1.md"
commit "fix(ui): draw the caret at the end of the text"
cat >"$work/changelog-2.md" <<'EOF'
# Changelog

The changes in each release. The rules for the version numbers are in
docs/adr/0042-semantic-versioning.md.

## 0.2.2 (2026-12-22)

### Fixes

- **ui:** draw the caret at the end of the text

## 0.2.1 (2026-12-21)

No breaking changes, features or fixes.
EOF
expect "write above the newest section" 0 "" --write 0.2.2 2026-12-22
expect_file "write above the newest section" CHANGELOG.md "$work/changelog-2.md"
expect "refuse a version that has a section" 1 "" --write 0.2.2 2026-12-22
expect_file "refuse a version that has a section" CHANGELOG.md "$work/changelog-2.md"

# A file with no section yet gets the section at its end.
printf '# Changelog\n\nText.\n' >"$repo/CHANGELOG.md"
printf '# Changelog\n\nText.\n\n## 0.2.2 (2026-12-22)\n\n### Fixes\n\n- **ui:** draw the caret at the end of the text\n' \
    >"$work/changelog-3.md"
expect "write into a file with no section" 0 "" --write 0.2.2 2026-12-22
expect_file "write into a file with no section" CHANGELOG.md "$work/changelog-3.md"

# With no semantic versioning ADR, the new file names the ADR folder.
rm -r "$repo/docs" "$repo/CHANGELOG.md"
printf '# Changelog\n\nThe changes in each release. The rules for the version numbers are in\ndocs/adr.\n\n## 0.2.2 (2026-12-22)\n\n### Fixes\n\n- **ui:** draw the caret at the end of the text\n' \
    >"$work/changelog-4.md"
expect "write a new file with no ADR" 0 "" --write 0.2.2 2026-12-22
expect_file "write a new file with no ADR" CHANGELOG.md "$work/changelog-4.md"

# Usage errors.
expect "no version" 2 ""
expect "a version that is not X.Y.Z" 2 "" 1.2
expect "a version with a v" 2 "" v1.2.3
expect "a date that is not YYYY-MM-DD" 2 "" 1.2.3 12/22/2026
expect "too many arguments" 2 "" 1.2.3 2026-12-22 extra
expect "an unknown option" 2 "" --append 1.2.3
(cd "$work" && sh "$script" 1.2.3) >/dev/null 2>&1
status=$?
if [ "$status" -ne 2 ]; then
    echo "FAILED: outside a git repository: exit status $status, expected 2" >&2
    failures=$((failures + 1))
fi

if [ "$failures" -ne 0 ]; then
    echo "$failures case(s) failed" >&2
    exit 1
fi
echo "all changelog cases passed"
