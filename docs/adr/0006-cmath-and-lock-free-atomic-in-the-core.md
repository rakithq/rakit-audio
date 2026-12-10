# 6. The core can use `<cmath>` and lock-free `<atomic>`

Status: accepted (2026-12-10)

## Context

The core of each Rakit library uses only the standard library headers that
never allocate memory (ADR 0002, coding-conventions.md section 3.2). That
list has no `<cmath>` and no `<atomic>`. Rakit UI writes its own small math
helpers to stay inside the list.

An audio mixer needs much math: `sin` and `cos` for panning, `pow` and
`log10` for decibels and semitones, `exp` for filters and envelopes, `sqrt`
for equal-power curves. Own copies of these functions would be slow or
wrong at the edges, and the standard functions do not allocate.

The two thread roles of ADR 0005 need atomic values for the shared state.
`std::atomic` of a type that is not lock-free can use a hidden lock, which
can block the audio thread.

## Decision

1. The core can include `<cmath>`. It uses only the math functions, which do
   not allocate. It does not use the special math functions (for example
   `std::riemann_zeta`), because some standard libraries do not have them.
2. The core can include `<atomic>`. It uses only `std::atomic` types that are
   lock-free on each platform. A `static_assert` with `is_always_lock_free`
   checks each type that the core uses. The core does not use
   `std::atomic<T>::wait` and `notify`, because they can block.
3. This adds to section 3.2 of docs/coding-conventions.md in this
   repository. Other Rakit libraries keep the family list.

## Consequences

- The mixer, the panner and the effects use the standard math functions,
  which compilers know and make fast.
- A math function can set `errno`, which is per-thread state of the C
  library, not state of the core. The core gives each math function values
  inside its domain, so the result never depends on `errno`.
- Results of math functions can be a little different on each platform.
  Golden WAV tests therefore compare with a small tolerance (spec, Testing
  Decisions).
- A platform with no lock-free atomics of the needed sizes cannot build the
  core. All desktop and console targets have them.
