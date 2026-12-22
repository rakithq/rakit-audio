# 23. Mono output

Status: accepted (2026-12-21)

## Context

A player who hears with one ear, or who uses one earphone, misses each sound
that plays on the other side. The
[Xbox accessibility guideline 105](https://learn.microsoft.com/en-us/xbox/accessibility/xbox-accessibility-guidelines/105)
asks games for a mono output that sends all sound to both sides. Some systems
have such a setting of their own, but not all, and a player looks for it in the
settings of the game. An effect plug-in on the master bus could do it, but then
each game has to write it, and its mix file must name it.

## Decision

1. `rkau_context_set_mono` turns the mono output on or off for the whole
   context. It is a choice of the player, as the player volume (ADR 0022), so
   it is not in the mix file, and a mix file with its reload does not change
   it. The game saves it in its own settings file.
2. All speakers but the low frequency channel are added into one signal, which
   front left and front right both play. The low frequency channel stays as it is: it has no side, and a
   subwoofer plays it. The other speakers of 5.1 and 7.1 are silent. A player
   can use a headset or two speakers, and hears all sounds on each side.
3. The signal is half of this sum. For stereo, its peak is then never higher
   than the peak of the stereo output, so mono cannot clip where stereo does
   not. A sound in the middle keeps its level. A sound that was on one speaker
   only plays on both, each 6 dB quieter than that speaker was: 3 dB less for
   both speakers together, and 6 dB less for an ear that hears only that one.
   The other choice was 0.707 times the sum, which takes 3 dB less from such a
   sound. But it makes a sound in the middle 3 dB louder, and most music and
   dialog is there.
4. The mix comes after the volumes of the master bus and before its limiter.
   The sum of six or eight speakers can be higher than each of them, and the
   limiter then holds it, as it holds each loud mix. The debug levels of the
   master bus are the ones of the mono signal.
5. The change moves in a straight line over 20 ms, from the block of the next
   update, and turns back from where it is. The time does not come from
   `rkau_context_update`, because a settings screen can run with the game time
   at 0.
6. A call with the value that the context has already does nothing. So a game
   can set it in each frame, and the commands of its sounds keep their place in
   the queue.
7. The mixer holds the state, and not the buses: the buses of a new mix replace
   the ones before, and the mono output goes on through it.

## Consequences

- With mono off, the output is the same as before, sample for sample.
- Two sounds that are opposite on the left and on the right cancel each other
  in the sum. A wide stereo effect can get thin.
- A mix for 5.1 or 7.1 needs the limiter to be sure that mono does not clip.
- The panning of 3D sounds (ADR 0013) does not tell the side any more: a sound
  only gets up to 3 dB quieter on its way from the middle to one side. The
  distance, the cone and the Doppler pitch work as before. A game with sounds
  that tell a direction should show them on the screen too.
- One switch for each bus, or one output for the left ear only, can come later
  with no break.
