# 7. Event and mix data are TOML 1.1, read by an own parser

Status: accepted (2026-12-10)

## Context

Sound designers write the sound events and the mix of a game in data files
(spec, user stories 1 to 32). The engine loads these files at start and
again at each save (hot reload). The format must be easy to write by hand,
must show each mistake with a file, a line and a column, and must not need a
build step.

The core gets all memory from the host allocator, builds with exceptions
and RTTI off, and uses only the standard library headers that do not
allocate (ADR 0002). Most parsers of text formats do not fit these rules:
they allocate with the global operator new, throw exceptions, or are large.

The options:

- A. JSON. Well known, but it has no comments, and a missing or extra comma
  is a common mistake in a hand-written file.
- B. TOML. Comments, tables for each event, and arrays over many lines.
  TOML 1.1 (December 2025) also lets inline tables go over many lines, with
  a comma at the end, which suits lists of sound variants.
- C. An own format. No other tool can read or check it.

## Decision

1. Event files and the mix file are TOML 1.1. An event file has one table
   for each event: `[events.NAME]`.
2. The data module has its own TOML parser (`src/data/toml.cpp`). It uses
   the host allocator only, copies the strings of the values, so that the
   host can release the file text after the parse, and gives each error with
   its line and its column in code points.
3. The parser reads all of TOML 1.1 except date and time values: they give
   the error "dates and times are not supported". Sound data has no use for
   them.
4. Arrays and inline tables can be nested 64 levels deep, and a key can have
   64 parts. A deeper file gives an error, so that the parser stays on a
   small stack.
5. A known key with a wrong type is an error, and the file does not load.
   An unknown key is a warning, so that a newer file can load in an older
   library.

## Consequences

- Sound designers get comments, clear tables and errors with a place.
- The parser is a module seam with its own tests (text in, values and errors
  out), so a change to it does not need the C API tests.
- The library must keep the parser up to date with later TOML versions.
- A file with a date gives an error, not a value. A later ticket can add
  dates if a use comes.
