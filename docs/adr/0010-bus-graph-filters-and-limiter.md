# 10. The bus graph goes to the audio thread once, with built-in filters, a look-ahead limiter and exact pauses

Status: accepted (2026-12-11)

## Context

A sound designer writes the bus tree of a game in a mix file (spec, user
stories 19 to 22 and 52): buses with a parent, a volume, low-pass and
high-pass filters, and a limiter on the master bus. The game pauses a bus
to pause the game sound while the menu sound plays.

The audio thread must never wait or allocate (ADR 0005). The buses, their
filter state and their work memory must exist before the audio thread uses
them, and the game thread must not change them while the audio thread
renders.

The sound of the filters and the limiter goes into golden WAV files and into
the reference of each test, so their math is hard to change: a different
filter design or limiter rule changes the sound of each game.

A pause that cuts a voice at once clicks. A pause that ramps the voice out
must not lose or repeat frames of the sound, so that a resume plays on from
the same position.

## Decision

1. A context has one mix. `rkau_mix_load` reads the file on the game
   thread and makes all memory of the buses with the tag
   `RKAU_MEMORY_TAG_MIX`: the state of each bus, a work buffer of 256 frames
   for each bus other than master, and the limiter. The next
   `rkau_context_update` sends the new bus graph to the audio thread as one
   command, before all other commands of that update; when the queue is
   full, the commands of the update wait. After the command, only the audio
   thread uses the graph, until `rkau_context_destroy` releases it. Before a
   mix loads, the mixer uses a graph of its own with only the master bus. A
   second load gives `RKAU_ERROR_INVALID_ARGUMENT`. (Amended 2026-12-16: a
   reload of the mix file sends a new graph, and the old one goes back to the
   game thread, ADR 0017.)
2. The buses are in an order where each parent comes before its children.
   For each block, the mixer adds each voice to the buffer of its bus, then
   goes through the buses from the last to the first: each bus runs its
   high-pass filter, its low-pass filter and its volume, and adds its buffer
   to its parent. The master bus works in the output, and its limiter is the
   last step. A bus with no input and no filter tail does no work.
3. The filters are 2-pole Butterworth filters (12 dB per octave, Q =
   1/sqrt(2)) from the bilinear transform with a prewarped cutoff, as in the
   Audio EQ Cookbook of Robert Bristow-Johnson, in transposed direct form II
   with double precision. A cutoff is from 10 Hz to 0.45 times the sample
   rate. A filter state below 1e-20 becomes 0, so that a tail does not go
   on in subnormal numbers. (Amended 2026-12-16: the form is now the
   state-variable filter of ADR 0012, point 7, with the same response, so
   that snapshots can move a cutoff, ADR 0015.)
4. The limiter looks ahead L = round(1.5 ms × sample rate) frames, at
   least 1, and delays the output by L frames. For each frame:
   - the needed gain is ceiling / peak when the peak of the frame (the
     largest absolute sample of all channels) is above the ceiling, else 1;
   - the window minimum is the lowest needed gain of the last L + 1 frames;
   - the average is the mean of the last L + 1 window minimums;
   - the gain goes down to the average at once, and back up to it with the
     release: gain = average + (gain − average) × exp(−1 / (release × rate));
   - the output is the frame of L frames before, times the gain, for all
     channels, clipped at the ceiling.

   Each window minimum in the average covers the frame that leaves the
   delay, so the average is not above the gain that this frame needs, and
   the gain is not above the average. No sample goes above the ceiling, and
   the gain falls in a straight line over L frames before a peak. The clip
   only catches rounding. Before the first frame, the windows hold gain 1.
5. A pause of a bus pauses all buses below it. The voices of a paused bus
   play a ramp out of R = round(5 ms × sample rate) frames, at least 1, with
   the volumes R/R, (R − 1)/R, ... 1/R, and then do not play and keep their
   position. A resume plays a ramp in with the volumes 1/R, 2/R, ... R/R
   from that position. So each frame of the sound plays once, with a volume
   above 0: no frame is lost or played twice. A pause or resume in the
   middle of a ramp turns the ramp around from its volume. A start on a
   paused bus, also during its ramp out, waits with the voice at its first
   frame until the resume. The bus filters keep
   running, so their tails die away. A stop of a voice that does not play
   because of a pause ends the voice at once, also when the bus resumes in
   an update before the next render; a voice that fades out for a stop ends at the end of its
   fade or of the ramp out of its bus, which comes first. On the game
   thread, an instance on a bus that the game paused counts as silent for
   "stop_quietest" and voice steals, and an instance that the instance
   limit stops gives its voice at once when its bus is paused, because its
   fade out would make no sound.
6. A change of the volume of a bus ramps in a straight line over R frames.
   Volumes change only when the graph changes now: the master bus of the
   new graph takes the volume and the pause of the master bus before, and
   ramps to its own volume.
7. Instances that play when a mix loads stay on the master bus. The bus of
   an event is a name; the context finds it at the mix load and at each
   event file load after it. An event whose bus is not in the mix plays on
   the master bus, with a warning at the event file and the place of its
   bus key.

## Consequences

- The audio thread does no allocation for the mix, and the zero allocation
  tests of the render and of an unchanged update hold with buses, filters
  and the limiter.
- `tests/golden/make_goldens.py` has its own copy of the limiter, written
  from point 4, and the filter tests compare with the analog Butterworth
  formula after the bilinear transform, not with the library code.
- A limiter adds 1.5 ms of latency to the output. The filters and the
  limiter of the master bus start with no state: a mix that loads while the
  output plays can click once (a limiter gives 1.5 ms of silence), so a host
  loads the mix before it plays.
- The work memory of the buses is 256 frames × channels × 4 bytes for each
  bus other than master: 2 MiB at most, with 256 buses and 7.1 output.
- Hot reload of the mix needs a second graph and a way back for the old
  one (ADR 0017); snapshots change bus volumes through the ramps of point 6 (amended
  2026-12-16: ducking has a volume and a ramp of its own, ADR 0014, and the
  time of a ramp is the one of the change, ADR 0015).
