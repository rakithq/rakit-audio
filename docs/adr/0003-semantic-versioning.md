# 3. Semantic versioning

Status: accepted (2026-12-08)

## Context

Git flow puts each release on `main` with a tag `vX.Y.Z`, but no rule told
which part of the number changes. docs/c-api-rules.md already holds the
version in the header (rule 8), gives `rkxx_get_version()` (rule 5.5), and
makes CI stop a break of the ABI that does not change the version (rule
9). These rules tell how a host checks a version, not what a version
promises. This decision applies to all Rakit libraries.

## Decision

1. Each library has its own version (for example Rakit UI 0.3.0 and Rakit
   Audio 0.1.0), in its own repository and with its own tags. The libraries
   are independent, so a release of one library does not change the
   version of another. The other choice was one version for the family; it
   gives a new version to a library with no changes.
2. The version follows Semantic Versioning 2.0.0. A break is one of these
   changes:
   - a change to the C API or the ABI of the main header
     (`include/rakit_<name>.h`) that rule 9.1 does not accept as an
     addition;
   - a change to the result of input that the library accepts now (for
     example the layout or the draw list of an HTML and CSS file in Rakit
     UI). A fix that makes the result the same as the reference of the
     library (for Rakit UI, Chrome) where it was not before is not a break;
     it is a fix.

   A change to the C++ code behind the C API is not a break when the C API,
   the ABI and the result stay the same.
3. A header of an optional part for development (rule 1.1), for example
   `include/rakit_ui_debug.h` in Rakit UI, has a weaker promise: from 1.0,
   it can break in a minor version. A host that uses such a header must use
   a library with the same minor version as its header.
4. Before 1.0, the major version stays 0. A minor version (0.2.0 to 0.3.0)
   can break and can add features. A patch version (0.2.0 to 0.2.1) never
   breaks and adds no features: it has only fixes. Rule 8.3 already makes a
   host refuse a library with another minor version before 1.0, and the
   soname has the minor version before 1.0. From 1.0, the normal Semantic
   Versioning rules apply: a break needs a new major version, and a new
   feature needs a new minor version.
5. The first release of a library is `v0.1.0`, at the end of its first
   milestone. The version goes to 1.0 only when the ABI is in use in the
   maintainer's own engine and has stayed the same for some time. 1.0 is a
   promise to hosts and to language bindings, and a break after it costs a
   new major version.
6. The version in the header is the version of the next release. A pull
   request that makes a break sets the version that the break needs, as
   rule 9.2 already requires. A release branch (`release/X.Y.Z`) sets the
   final version, when it is not set already.
7. The changelog (`CHANGELOG.md`) comes from the Conventional Commit
   messages on `develop` since the last tag, at each release. Each feature
   branch goes into `develop` as one squash commit with the pull request
   title, so the changelog has one line for each pull request. `feat` lines
   go under features, `fix` and `perf` lines go under fixes, and a commit
   marked as breaking (`feat(ui)!:` or a `BREAKING CHANGE:` footer) goes
   under breaking changes. Other types (`ci`, `test`, `refactor`, `style`)
   do not go into the changelog. A person can edit the generated text on
   the release branch before the merge.

## Consequences

- A pull request title is also a changelog line and a version decision:
  `feat` asks for a new minor version, `fix` for a new patch version, and
  `!` for a break. Write the title for the reader of the changelog.
- A fix that changes the result away from the reference is a break, also
  when the old result was not intended. Mark it as breaking before 1.0, and
  change the minor version.
- The ABI check reads all of `include/`, so it also reports a break in a
  development header. From 1.0, the check must accept such a break in a
  minor version (point 3). This change can wait until 1.0.
- The ABI check compares each pull request with its base commit, not with
  the last release. So a planned break of the ABI before `v0.1.0` also
  needs a new minor version, although no host uses 0.1.0 yet.
- Each library has its own copy of this decision (Rakit UI: ADR 0013). A
  change to it goes into each library by hand, as other template changes.
