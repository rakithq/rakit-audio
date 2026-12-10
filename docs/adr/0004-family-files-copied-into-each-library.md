# 4. Family files: a copy in each library, with a drift check

Status: accepted (2026-12-09)

## Context

All Rakit libraries use the same test runner (ADR 0001), the same golden
file compare, the same check scripts (ABI, format, lint) and the same
changelog script. Each library starts as a copy of this template, so each
library has its own copy of these files. The copies can become different
over time: a fix in one library does not go into the others.

The libraries are fully independent. A user can build and test one library
without any other Rakit repository, and the cloud machine that builds the
libraries cannot download at configure time.

Two options:

- A. Keep the files in the template. Each library has a copy, and a check
  finds the differences between a copy and the template.
- B. Make a dev-only repository `rakithq/rakit-test`. Each library gets it
  at build time, for tests only, at a pinned version.

## Decision

Option A. The files that must be the same in all libraries (the "family
files") are listed in `scripts/family-files.txt`. These files do not
contain a library name.

1. A fix to a family file goes into the template first, then into each
   library as a copy of the template file.
2. `scripts/check-family-files.sh TEMPLATE` compares each family file with
   the same file in a checkout of the template.
3. The CI job "Family files (against rakit-template)" runs the script
   against `develop` of rakit-template. A difference gives a warning, not a
   failure: a library can be ahead of the template for some time, while the
   fix goes into the template.
4. The golden file compare is generic: `matches_golden(folder, name,
   actual)` in `tests/support/golden.hpp`, with no library name and no
   library type in it. Each library gives its own golden folder.
5. Test code that only one library needs stays in that library (for example
   the browser compare of Rakit UI, or a compare of audio files).

## Consequences

- One source to fix (the template), and no download at build time. A
  library builds and tests with no other Rakit repository.
- A fix is copied by hand into each library. The drift check shows a copy
  that was not updated.
- Option B stays possible later, for example if the family files become
  large or other people want to use the runner. The list of family files
  shows what to move.
- This updates ADR 0001: the runner is one of the family files.
