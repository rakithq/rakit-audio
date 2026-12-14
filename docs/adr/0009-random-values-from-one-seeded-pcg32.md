# 9. Random values come from one seeded PCG32 on the game thread

Status: accepted (2026-12-11)

## Context

Sound events pick variants at random, and draw a random volume and pitch
for each new instance (spec, user stories 4 and 5). Tests, golden WAV files
and game replays need the same sound from the same calls: a host must be
able to fix the random values. The core has no global state, so the
library cannot use `rand()` or a shared generator, and the C++ random
engines differ between standard libraries in their distributions.

The choice is hard to change: a different generator, seed rule or order of
draws changes the sound of each event with random values, and so each
golden file and each replay of a host.

## Decision

1. Each context has one generator: PCG32 (XSH RR, 64-bit state, 32-bit
   output) of Melissa O'Neill, with the fixed stream (increment)
   `0xDA3E39CB94B95BDB` of `PCG32_INITIALIZER`. The seed steps are the
   ones of `pcg32_srandom_r`: state 0, one step, add the seed, one step.
2. The seed is `random_seed` (uint64) at the end of `rkau_context_desc`.
   The seed 0 gives the fixed default seed `0x853C49E6748FEA9B`, so that a
   host that sets nothing gets the same sound at each run.
3. All draws happen on the game thread, in `rkau_event_play`. The audio
   thread draws nothing, so that the sound does not depend on the timing
   of the two threads.
4. A play draws in this order: the variant, the volume, the pitch. A draw
   happens only when there is more than one choice: a pick from two or
   more variants (for "random_no_repeat", from two or more variants other
   than the last one), and a range whose minimum is less than its maximum.
   A play that fails draws nothing.
5. A whole number below N comes from rejection: values below
   `(2^32 - N) mod N` are skipped, then the result is the value mod N. A
   value in a range is `min + (max - min) * u`, with `u` the top 24 bits of
   one output times 2^-24, in double precision, kept inside the range.
   "random" picks a number below the variant count. "random_no_repeat"
   does the same for its first pick; after that it picks a number below
   the count minus 1 and adds 1 when the number is not less than the last
   variant, so that it skips over the last variant with one draw.
6. `tests/golden/make_goldens.py` has its own copy of the generator and of
   the draws, written from this record and the PCG32 paper, not from the
   library code. Its output matches the demo vector of the PCG32 reference
   code (seed 42, stream 54: `0xa15c02b7 0x7b47f409 ...`).

## Consequences

- The same seed and the same calls give the same picks, volumes and
  pitches on each platform. The sound can still differ a little because of
  the float math (ADR 0006), which the golden tolerance covers.
- A game that wants other random values for each run sets a seed from its
  own clock.
- A later feature that draws random values (for example random start
  positions) must add its draws after the ones of point 4, or the sound
  of existing events changes.
- One generator per context means that the values of one event depend on
  the plays of other events between them. A host that needs a fixed
  sequence for one event must keep the order of all its plays.
