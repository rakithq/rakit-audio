# Releasing

A release puts the code of `develop` on `main` with a tag `vX.Y.Z`. What
each part of the version promises is in
[ADR 0003](adr/0003-semantic-versioning.md). The steps below use version
0.2.0 as an example.

## Before the release

- All pull requests for the release are merged into `develop`, and CI on
  `develop` is green.
- Find the version (ADR 0003, point 4). Before 1.0, a breaking change or a
  new feature since the last tag needs a new minor version. When there are
  only fixes, use a new patch version. The changelog script shows the
  breaking changes, features and fixes since the last tag:

  ```sh
  sh scripts/changelog.sh 0.2.0
  ```

## Steps

1. Make the release branch from `develop`:

   ```sh
   git fetch origin
   git switch -c release/0.2.0 origin/develop
   ```

2. Make sure that `RKAU_VERSION_MAJOR`, `RKAU_VERSION_MINOR` and
   `RKAU_VERSION_PATCH` in `include/rakit_audio.h` give the version of the
   release. A pull request with a planned break sets them already (ADR 0003,
   point 6). If not, change them on the release branch.
3. Add the section of the release to `CHANGELOG.md`, then read it and edit
   the text if necessary:

   ```sh
   sh scripts/changelog.sh --write 0.2.0
   ```

4. Commit with the subject `chore(release): 0.2.0`, push the branch, and
   open a pull request into `main`. Merge it with a merge commit, not with a
   squash.
5. Tag the merge commit on `main` and push the tag. Only an organization
   admin can push a `v*` tag.

   ```sh
   git fetch origin
   git tag -a v0.2.0 -m "Rakit Audio 0.2.0" origin/main
   git push origin v0.2.0
   ```

6. Make a GitHub release from the tag, with the section of `CHANGELOG.md` as
   its text.
7. Merge `main` back into `develop` with a pull request and a merge commit.
   GitHub deletes the release branch after the merge into `main`, so push it
   again at the merge commit first:

   ```sh
   git push origin origin/main:refs/heads/release/0.2.0
   ```

   Do not use a squash merge for this pull request. The changelog script
   finds the last tag only when `develop` contains it. When `develop` does
   not contain a version tag, the script stops with an error.

## The first release

Before the first release there is no version tag, so the changelog script
reads all commits. Read the section with care: the first commits of a new
library (the build, the CI, the first fixes) do not help a user. Remove
those lines, and write a short introduction of the library above the
groups.

## Fix releases

A fix for a release that cannot wait for `develop` goes on a branch
`hotfix/0.2.1` from `main`. Do steps 2 to 7 with that branch in place of the
release branch.
