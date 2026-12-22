# 19. Debug data: the game thread reads what the audio thread measured

Status: accepted (2026-12-19)

## Context

An engine developer must find out why a sound does not play: it is
virtual, its bus is silent, a pool is full, or the render is too slow
(user story 60). The spec puts these values in a debug header with a weaker
stability promise (ADR 0003, rule 3).

Some values are on the audio thread: the play positions, the levels of the
buses and the time of each render call. The audio thread must never wait or
allocate, and the game thread must not stop it (ADR 0005). The core cannot
read a clock, because it calls no function of the operating system (c-api
rules 7.2).

## Decision

1. The debug tools are in `include/rakit_audio_debug.h`, in the same
   library. All calls are on the game thread, also in the notification
   callback. They make no allocation and never wait.
2. The values that cost nothing are always on: the memory of each memory
   tag, the use of each fixed-size pool, and the counters of stream
   underruns and dropped markers. `rkau_debug_enable` turns on the values
   that cost time on the audio thread: the render times, the play positions
   and the bus levels. The change applies at the next update, through the
   command queue, as all other changes for the audio thread. Since
   [ADR 0024](0024-start-position-and-loop-points.md), games need the play
   positions too, so the audio thread always stores them. The switch only
   tells if `rkau_debug_voice` has them, else 0.
3. A meter between the library and the host allocator counts the memory of
   each tag, now and at its peak. The values are the same as the host
   counts, with no help from the host.
4. The host gives the clock of the render times: a callback that gives
   nanoseconds. The desktop helpers give one from the steady clock
   (`rkau_desktop_clock_get`). Render times with no clock are an error.
5. The audio thread collects the render times and the bus levels in windows
   of 100 ms of output. A window ends at the end of a render call (render
   times) or of a mixer block (bus levels), when it has 100 ms or more. At
   the end of a window, the audio thread publishes the values, and the game
   thread reads the last complete window. So the values do not flicker at
   the rate of the render calls, and a short peak stays in the window.
6. The published values are 64-bit atomic words with a sequence count (a
   sequence lock). The audio thread writes with no wait. A read on the game
   thread tries again when a write was in progress. When all tries fail,
   it gives the values of its last read, which it keeps in memory of its
   own, so a read never gives zeros that look like silence. All shared values are atomic, so ThreadSanitizer checks
   them.
7. A bus level is the peak and the RMS of each output channel, as linear
   amplitudes, at the output of the bus: after its filters, reverb,
   effects, volume, ducking and pause. The master bus is measured after the
   limiter, which is what the device gets, except during the short fade
   between the old and the new bus graph after a mix load: the levels are
   of one graph only. The levels carry the number of
   the bus graph that they belong to. After a mix load, a bus has levels of
   zero until the first window of the new graph, so a level never goes to
   the wrong bus.
8. The voice list has one row for each live instance, in the order of the
   instance slots: its handle, event, bus, state, priority, the loudness
   that the voice choice uses (ADR 0016), its play position and its 3D
   position. The names are pointers into the memory of the library, valid
   until the next load of their file. The host gives an array and its
   capacity, and gets the count of all rows.
9. The memory of the bus levels (about 70 KB) comes from the host at the
   first `rkau_debug_enable` that turns them on, and stays until the
   context is destroyed. A game that never turns them on never pays for
   them.

## Consequences

- A game in release can keep the always-on values for its own overlay at no
  cost, and turn on the others only when the overlay is open.
- The render times measure the whole render call of the host, with the
  time of the clock calls. A clock that is slow to read makes the times
  larger.
- A value can be up to 100 ms old, and a change of the enabled parts applies
  one update later.
- The play position of a voice is the one after its last mixer block. A
  host that renders in large calls sees it move in large steps.
- Before 1.0 the debug header can change in any minor version, as the
  others. After 1.0 it can change in a minor version (ADR 0003, rule 3).
