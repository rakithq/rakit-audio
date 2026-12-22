# 24. Start position and loop points

Status: accepted (2026-12-21)

## Context

Each sound started at its first frame, and a loop repeated the whole file.
Two things that most games need were not possible:

- music that goes on where it stopped, for example after a fight or after the
  load of a saved game,
- music with an intro that plays once, and then a part that repeats.

The three load modes find a place in a sound in different ways. Decoded
samples have an address. A Vorbis file in memory has a table of places from
its load. A stream reads its file in blocks, and an Ogg Vorbis file does not
tell at which byte a frame is.

The choice is hard to change: the functions are part of the C API, the keys
are part of the event files, and a sound designer sets loop points in the
sound files with other tools.

## Decision

### The start position (`rkau_event_play_at`)

1. The game gives the position at the play, in seconds of the sound file. It
   works in each load mode and for decoder plug-ins. There is no function
   that moves a sound that plays: a game stops the sound with a fade and plays
   it again at the new place, so the two sounds cross over with no click.
2. `rkau_instance_get_play_position` gives the position of an instance, also
   in seconds of the file. In a loop it goes back at each pass. A game can
   give its value to `rkau_event_play_at`, also after the load of a saved
   game.
3. Both use a `double`. The library rounds the position to the nearest frame
   of the file. A `float` cannot name each frame after some minutes: at 10
   minutes, its steps are 61 microseconds, and a frame at 48 kHz has 21. A
   `double` names each frame of a file of any length that a game has, so
   `frame / sample_rate` always gives that frame.
4. A sound that starts in the middle fades in over 5 ms, because its first
   sample is not near 0. A longer `fade_in` of the event takes the place of
   this fade.
5. A position after the end of a sound with no loop is not an error: the
   instance ends at the next update, with its "ended" notification. In a loop
   to the end of the sound, a position after it goes on inside the loop, at the
   place where the sound would be after that time. So a game can use the time
   since the start of a level as the position, with no knowledge of the length.
   A position after a loop that ends before the sound plays the rest of the
   sound ([ADR 0025](0025-loop-ending.md); before, it went into the loop too).

### The loop points

6. The event keys `loop_start` and `loop_end` are in frames of the sound file.
   Audio tools give loop points in frames, and a time in seconds would need
   many digits for a loop with no click. `loop_end` is the first frame that
   does not play. The default is the whole file.
7. The points can also come from the sound file: the first forward loop of the
   "smpl" chunk of a WAV file, or the comments `LOOPSTART` with `LOOPLENGTH`
   or `LOOPEND` of an Ogg Vorbis file. Music tools write them. The event keys
   win. They apply to all variants of the event, so variants with different
   loops keep them in their files.
8. The points only count with `loop = true`. So a file that has loop points
   for another tool plays as before in an event with no loop. But in an event
   with a loop, such a file now repeats only its loop: this changes what
   existing WAV files with a "smpl" loop play.
9. The first pass plays from the start of the sound to the loop end. The next
   passes play from the loop start to the loop end. The part after the loop
   end plays only when the game ends the loop
   ([ADR 0025](0025-loop-ending.md)). The jump is exact to the frame, and the
   resampler reads over it. The library makes no crossfade there: the author
   of a loop makes its two ends fit.
10. Bad points never stop a sound. A loop start that is not before the loop
    end, or not in the file, gives a warning, and the whole file loops. A loop
    end after the last frame gives a warning, and the loop ends at the last
    frame: some tools write an end that is one frame too large. In the event
    file, a `loop_start` that is not before `loop_end` is an error, because
    the file itself is wrong.
11. In a stream, a loop must have at least 0.25 seconds. Each pass takes at
    least one block of the ring, so a shorter loop needs more reads than a host
    can give in time. A sound in memory that decodes while it plays needs at
    least 0.01 seconds, because each jump decodes some packets again. A decoded
    sound can loop any part. A loop that is too short gives a warning, and the
    whole sound loops.

### Markers

12. A position that jumps into the middle of a region gives the start of the
    region, and a jump out of a region gives its end. So a game that turns
    something on at the start and off at the end is always right. A jump from
    one place in a region to another place in it gives neither.
13. The other markers before the start position do not fire: the player did not
    hear them. A marker at the loop end is after the loop, so it does not fire,
    unless the loop end is the end of the file (ADR 0011) or the game ends the
   loop (ADR 0025).

### Streams

14. A stream opens with the start of its file, which has the headers. When the
    play starts at another place, or when the blocks that it read go past the
    loop end, it reads its ring again from the correct byte before the voice
    starts. A stream that plays its whole file from the start reads nothing
    twice.
15. An Ogg Vorbis stream finds the byte of a frame with a search: one read of
    the end of the file for its length, and then a few reads of one block, each
    one nearer to the frame. Each page of an Ogg file tells the position of the
    middle of its last packet. A decoder can already have some frames after it,
    so the search counts them. A load of a stream still reads nothing, and only
    a play with a start position or loop points pays for the search: it starts
    a few updates later. A file in which almost each page is larger than a
    block and starts in the middle of a packet needs many more reads. Encoders
    do not make such files.
16. The search runs on the game thread, before the voice starts. It also keeps
    the state of the decoder at the loop start, so the audio thread jumps with
    a copy of that state and decodes at most two packets that it does not play.
17. A decoder plug-in tells the byte of a frame with its `seek`, on the game
    thread before the start of a stream. So `seek` of a stream now gets other
    frames than 0. The frames before the loop end must come from the bytes
    before the byte of the loop end, or from the one block after it.

### Not used

- A table of places for each stream, made at the load. The load would read the
  whole file, and a stream exists so that it does not.
- Loop points in seconds, or as names of markers.
- A crossfade at the loop point. It would hide a bad loop, and change a good
  one.

## Consequences

- The audio thread stores the play position of each voice after each block:
  one relaxed atomic write. Before, it did so only for the debug tools.
- The position that a game reads is the one after the last block that rendered,
  and not the one that the player hears: the output device adds its delay.
- A WAV stream with a loop and no loop keys reads the chunks after its samples
  before it starts, also with no notification callback: they can have the
  "smpl" chunk. When that chunk is behind a large one, such as a cover image,
  the stream needs one more read for each large chunk.
- A stream of a decoder plug-in that gives no frame count knows its end only
  when the voice is there. A start position after it gives the loop start, or
  the end of a sound with no loop.
- The core also uses `<optional>`, for loop points that an event does not have.
  It never allocates memory, as the other headers of
  [ADR 0002](0002-no-allocation-standard-library-and-std-expected.md).
- The memory of each stream has one more decoder state for the loop start, one
  for the ending (ADR 0025), and two for the search.
