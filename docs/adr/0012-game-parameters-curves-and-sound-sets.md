# 12. Game parameters, curves and sound sets

Status: accepted (2026-12-15)

## Context

A sound designer wants the game to drive a sound: a car engine sounds
faster with its speed, and footsteps on stone and on grass use different
files (spec, user stories 14 to 18, 46 and 50). The game sets a value; the
data file says what the value changes. The game sets values in each frame,
so a set must do no string work and no allocation, and a fast change must
not click.

The choice is hard to change: the keys of the event files, the meaning of
a parameter id and of a value number, and the time when a value applies
are part of the data format and of the C API that hosts build on.

## Decision

1. Each event declares its own parameters in `[events.NAME.params.PARAM]`,
   at most 8. A number parameter has a `range` (its ends fit in a float,
   because the game sets values as floats), a `default` (the start of
   the range when it is not given) and a `smoothing` time. A named
   parameter has a list of 1 to 32 `values` and a `default` (the first
   value when it is not given).
2. `rkau_param_find` gives one id for each parameter name in the context,
   for all events that have a parameter with that name. One name has one
   kind in all events: a load whose parameter has the other kind of an
   earlier one fails with an error. For a named parameter,
   `rkau_param_find_value` gives one number for each value name, for all
   events, from 1 on: 0 is never a value number, as 0 is never an id, so a
   failed find cannot pick a value. The game finds ids and numbers once,
   and sets a value as a `float`: a number, or a value number.
3. `rkau_event_set_param` sets the start value of a parameter for the later
   plays of an event; each play copies the start values. This is how the
   game picks the sound set of a one-shot sound before its play.
   `rkau_instance_set_param` sets the value of a playing instance.
4. A value outside the range (the float nearest to an end counts as that
   end, because the game passes a float and the file gives a double), NaN,
   or a value number that the event does not have gives
   `RKAU_ERROR_INVALID_ARGUMENT`, and a parameter that the
   event does not have gives `RKAU_ERROR_NOT_FOUND`. A failed set changes
   nothing. There are no new result codes.
5. A curve maps a number parameter to `volume_db`, `pitch_semitones`,
   `low_pass_hz` or `high_pass_hz` with 1 to 64 points. Between two points
   the value moves in a straight line in dB, in semitones, or in octaves
   for a cutoff; outside the points, it stays at the first or the last
   value. The dB and semitone values of all curves add to the random
   values of the instance, and each sum stays in the limits of its event
   key. The lowest low-pass cutoff and the highest high-pass cutoff win.
   The game thread computes the curves in `rkau_context_update`; the
   steal rules and `stop_quietest` use the volume with the curves.
6. `smoothing` is the time in seconds that a change across the full range
   takes, in a straight line, counted in the `dt` of the updates. A speed
   that a double cannot hold (a huge range or a tiny time) jumps, as 0 does. A value
   set before the instance starts applies at once. The mixer moves each
   change of the volume of a voice in a straight line over 5 ms, the
   length of the bus ramps, so a jump never clicks; a pitch change applies
   at the next render block.
7. A voice of an event with a filter curve has a 2-pole Butterworth
   low-pass or high-pass filter, with the response of the bus filters
   (docs/adr/0010-bus-graph-filters-and-limiter.md), on its two channels.
   Its form is the state-variable filter of the topology-preserving
   transform, not the biquad that the buses had then: a biquad whose coefficients
   jump rings far above its input (QA measured +27 dB), and this form does
   not. A cutoff change moves in octaves over the same 5 ms, but at most
   one octave in each 5 ms (a jump of 11 octaves takes 55 ms), with new
   coefficients for each 8 frames: a faster move leaves the state far from
   the new cutoff, and the output of a high-pass drop went above its
   input. So a curve that moves volume and a cutoff together can move the
   cutoff later than the volume. A cutoff stays at most at 0.45 times the
   output rate. A voice of an event with no filter curve has no
   filter and costs no filter work.
8. A named parameter of an event can pick a sound set (`sound_sets`): a
   list of variants for each value. A play uses the set of the value of
   that parameter at the play, or the `sounds` of the event for a value
   with no set. A change of the value later changes no sound that plays.
   Each set keeps its own pick state.

## Consequences

- One parameter name means one thing for the game in all events; two
  events can still give it different ranges.
- The game can set the start values of an event from many places in one
  frame; the last set before a play wins.
- A value changes the voice at most once for each update, so the steps of
  a smoothed change have the length of a game frame, and each step ramps
  over 5 ms.
- Global parameters (one value for all events, such as the time of day)
  are not part of this decision.
