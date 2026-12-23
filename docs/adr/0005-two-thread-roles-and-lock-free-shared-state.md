# 5. A context has two thread roles, with lock-free shared state

Status: accepted (2026-12-10)

## Context

The C API rules of the Rakit family say that one thread uses a context at a
time (c-api-rules.md, rule 7.3). A UI library can follow that rule: the game
calls it from one thread, once per frame.

An audio library cannot. The audio device asks for samples on its own
thread, at its own time, and it must get them before a deadline of a few
milliseconds. If the audio callback waits for the game thread, for example
for a lock that the game thread holds during a slow frame, the device plays
silence and the player hears a drop-out. The game must also play sounds,
set parameters and move the listener from the game thread, while the audio
thread renders.

Rakit Audio makes no threads (spec, Problem Statement): the host owns the
game thread, the audio device and its callback thread.

## Decision

1. A context has two thread roles:
   - **Game thread:** all functions of the C API, except the two below, from
     one thread at a time.
   - **Audio thread:** only `rkau_context_render`, from one other thread at a
     time. It can run at the same time as calls on the game thread.
   - **Any thread:** only `rkau_stream_read_complete`, which the host calls
     when an asynchronous stream read is done. It only sets one atomic value:
     the state of the block of the read, with one compare and swap, so that
     a second completion of the same read gives an error until the block
     gets a new read. The host completes each read once.
2. The game thread and the audio thread share only fixed-size, lock-free
   state: a command queue from the game thread to the audio thread (one
   producer, one consumer), a marker notification queue from the audio
   thread to the game thread, one "finished" value for each voice slot, one
   ring of stream blocks for each active stream, and a block of debug data
   that the audio thread writes and the game thread reads. Each voice slot
   also has a "left" value from the audio thread and the step of a virtual
   voice from the game thread (amended 2026-12-16, ADR 0016). The audio
   thread also gives the count of the bus graphs that it took (amended
   2026-12-16, ADR 0017), the state of the music, and a block with the time of
   the last render calls and the places of the music, for the beat (amended
   2026-12-23, ADR 0027).
3. No function takes a lock, waits, or allocates memory on the audio thread.
   A full queue never blocks. A full queue from the audio thread drops the
   new item and counts the drop in the debug data. The command queue from
   the game thread loses nothing: the game thread keeps each change that
   does not fit and sends it at the next `rkau_context_update` (amended
   2026-12-10, with the first command queue).
4. The host must not call `rkau_context_destroy` while `rkau_context_render`
   runs. The host stops its audio callback first. The host also completes
   each stream read that it took before the destroy, because its I/O
   thread writes into the stream ring: `rkau_context_destroy` gives
   `RKAU_ERROR_INVALID_ARGUMENT` and does nothing while a read is pending
   (amended 2026-12-11, with the first streams).
5. This replaces rule 7.3 of docs/c-api-rules.md in this repository. Other
   Rakit libraries keep the family rule.
6. The "finished" value of a voice slot is the number of the start command
   of the sound that stopped, not a flag. The game thread can then give a
   voice that still plays to a new instance (a voice steal): a late stop
   of the old sound cannot end the new instance (amended 2026-12-11, with
   priorities and instance limits).

## Consequences

- The game thread never blocks the audio thread, so a slow frame does not
  make a drop-out (spec, user story 44).
- The host can call `rkau_context_render` from any audio callback, including
  the SDL3 adapter and an offline render on the game thread.
- Each piece of shared state needs a stress test with two threads, and CI
  runs those tests with ThreadSanitizer on Linux and macOS.
- Game thread state changes reach the mixer only through commands, so a
  change applies at the next render block, not inside the current one.
- Shared state uses `<atomic>`, which the core could not use before. ADR
  0006 allows it.
