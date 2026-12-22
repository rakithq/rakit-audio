# 25. The ending of a loop

Status: accepted (2026-12-21)

## Context

A loop with loop points plays its intro once and then its loop, until the
game stops it ([ADR 0024](0024-start-position-and-loop-points.md)). The part
of the sound after the loop end never played. But many sounds have three
parts: an engine starts, runs and stops, and music has a last chord. With a
fade out, such a sound ends in the middle of its loop. With a second event
for the last part, the game must find the correct time itself, and cannot
join the two parts to the exact frame.

A voice has one play position and one decoder. A stream reads some blocks
ahead: near the end of a pass, its ring has the start of the next pass
already, and not the part after the loop end. With the default settings, the
ring holds about 0.8 seconds of 16-bit stereo samples at 48 kHz, and some
seconds of an Ogg Vorbis file.

The choice is hard to change: the function is part of the C API, the keys are
part of the event files, and a game counts on the time when a sound ends.

## Decision

### The function and the keys

1. The ending is the part of a sound after its loop end.
   `rkau_instance_end_loop` tells an instance to leave its loop: it plays its
   ending once, and then it ends with its "ended" notification. The next
   `rkau_context_update` sends the change, as for a stop.
2. The event tells how the loop ends, and not the call, because the sound
   designer knows what fits the sound. The key `loop_exit` is:
   - `pass_end`, the default: the pass that plays goes on to the loop end, and
     the ending follows with no gap. It fits music.
   - `now`: the sound crosses over from its place to the start of the ending
     at once. It fits an engine.
3. The key `loop_exit_fade` is the time of the crossfade of `now` in seconds,
   as `fade_in` and `fade_out` are. The default is 0.01, and the most is 1. The
   sound at the two
   places is not the same, so a jump with no crossfade would click.
4. In the intro, the same rules apply: with `pass_end`, the sound goes on
   through the intro and the loop part once, and then into the ending. With
   `now`, it crosses over from the intro.
5. A loop that ends at the end of its sound has no ending. With `pass_end`, it
   ends after the pass that plays. With `now`, it fades out over
   `loop_exit_fade`.
6. The call does nothing for a sound that does not loop, for a loop that
   leaves already and for a sound that fades out after a stop. There is no way
   back into the loop: a game plays the event again.

### The other rules of an instance

7. An instance in its ending is a playing one. It counts for `max_instances`,
   and `rkau_instance_stop` fades it out.
8. The limit of an event (`at_limit`) and `rkau_bus_stop_all` fade an instance
   out as before, with no ending. They make room or silence, and an ending can
   be long.
9. A paused instance keeps the change, and leaves its loop after the resume.
   A virtual instance leaves its loop at the same frame as a real one, and
   ends at the same time. With `now` and no ending, it ends at once, as after a
   stop: nobody hears its fade.
10. A start position in the ending plays the rest of the ending, and the
    instance does not loop. After the end of the sound, the instance ends at
    once. This changes point 5 of ADR 0024, which put such a position back in
    the loop. So a game that saves the position of a sound in its ending goes
    on in the ending. A loop to the end of its sound keeps the rule of ADR 0024.

### Markers

11. The markers of the ending fire once, and a marker at the loop end fires
    too. With `now`, the markers that the sound skips do not fire. A region
    that the sound leaves gives its end, and one that it goes into gives its
    start, as at the jump of a loop.

### How it works

12. The crossfade works on the frames of the sound, before the resampler. So
    the voice still has one play position, and the mix of the voices does not
    change. A pitch change makes the crossfade shorter or longer. The two sounds
    add up in straight lines: at frame k of a crossfade of F frames, the ending
    has the share (k + 1) / (F + 1). The crossfade is not longer than the ending.
13. A sound in memory plays the loop and the ending of the crossfade with the
    one decoder of its voice: for each part of a block it goes to the one place,
    and then to the other. Each change costs what the jump of a loop costs, and
    a voice never needs a second decoder.
14. A stream cannot go to another place so fast. It plays the first frames of
    its ending from memory in both modes: samples that the game thread decoded
    before. When it leaves its loop, it gives its ring back, and the game thread
    fills it again from the place after these frames. So the ending comes at the
    exact frame, whatever the ring had read.
15. All instances of a stream sound share these samples, for each pair of loop
    points: one ring of memory, and the time of the crossfade. The load of the
    event file gets the memory, because a play and an update allocate none. The
    first play of the sound reads them, and starts some updates later for it.
16. The resampler reads up to 3 frames ahead, so the source of a voice can be
    in the next pass when the change comes. The voice then takes the frames
    after the loop end again from the ending. It plays no pass more.

### Not used

- A mode as an argument of the call. Each place in the game that ends the
  sound would need to know what fits it.
- A new state for an instance in its ending. A game that needs the time can
  put a marker at the loop end.
- Letting the ring of a stream run out before the ending. It needs no memory,
  but a short loop could play some passes more.
- A second decoder for the crossfade. It would take the decoder of another
  sound.

## Consequences

- Each stream sound of an event with `loop = true` uses one more ring of
  memory, and the frames of the crossfade with `now`, also when it has no
  ending: a load does not read the file, so it
  does not know. Only an event with a `loop_start` and no `loop_end` tells that
  there is none.
- When the host cannot read the start of the ending, or it is broken, the loop
  still plays, and that play has no ending.
- The game thread decodes the kept part, also with a decoder plug-in. So
  `decode` of a plug-in can run on the two threads at the same time, with
  different voice memory.
- The kept samples of a crossfade are for stereo at 48 kHz. A stream with a
  higher sample rate also uses up to half of the kept ring for it, and only a
  crossfade that needs more is shorter than `loop_exit_fade`.
- The kept samples are 32-bit, so they last a shorter time than a ring of the
  file: 0.43 seconds in stereo at 48 kHz with the default blocks, against 0.85
  for 16-bit PCM. A host with slower reads than that can play the loop with no
  gap and have a gap in the ending.
- A stream file that changes on the disk needs `rkau_file_changed`, so that
  its next play reads the ending again.
