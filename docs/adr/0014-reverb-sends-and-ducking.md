# 14. A delay network reverb on a bus, sends after the volume, and ducking on the game thread

Status: accepted (2026-12-16)

## Context

A sound designer wants rooms, halls and caves to sound real, and dialog to
be clear over the music (spec, user stories 23 and 24). A reverb is too
slow for each voice, so many buses share one: each bus sends a part of its
sound to a bus with the reverb. A ducking rule makes one bus quieter while
another one plays.

The keys of the mix file and the meaning of `decay_seconds` are hard to
change, because each game sets its rooms with them. The algorithm decides
the sound of each room and the work memory. The audio thread must never
allocate or wait (ADR 0005), and the time of ducking must follow the game
time, so that a game that stops its updates stops it too.

Three reverbs were compared on the same sounds: parallel comb filters with
all-pass filters after them (Freeverb), a plate (the figure-of-eight loop of
Dattorro) and a feedback delay network. The delay network was the fastest
of the three, its decay time is a direct setting and not a result of other
ones, and its eight lines give different echoes to each speaker of 5.1 and
7.1 with no more work.

## Decision

1. A table `[bus.NAME.reverb]` puts a reverb on a bus, with the keys
   `decay_seconds` (0.1 to 20, default 1.5), `room_size` (0 to 1, default
   0.5), `damping` (0 to 1, default 0.5) and `pre_delay_ms` (0 to 200,
   default 10). The bus plays only the echoes, so there is no key for a mix
   of both: the dry sound goes through its own bus, and the level of the
   send sets the part of the reverb. A voice can play on the reverb bus; it
   then has only echoes. The master bus cannot have a reverb, because all
   dry sound goes through it.
2. The reverb is a feedback delay network of eight lines:
   - The left input is the sum of the left channels and the right input the
     sum of the right ones; the center goes to both times 1/sqrt(2), and the
     low frequency channel to none. Each input goes through the pre-delay
     and four all-pass filters (2.96, 2.23, 7.90 and 5.77 ms, gains 0.7,
     0.7, 0.6, 0.6).
   - The delays are 59.7 to 116.5 ms at room size 1, times 0.125^(1 -
     room_size), each made longer to the next prime number of frames.
   - The input of a line goes through a one-pole low-pass filter, and its
     output through the gain 10^(-3 × delay / decay), so that each way through the network
     falls by 60 dB in `decay_seconds`. The filter makes the decay time at
     5 kHz (1 - 0.9 × damping) × `decay_seconds`, but a line keeps at
     least 5% of its 5 kHz sound for each pass.
   - A Hadamard matrix with the energy gain 1 mixes the lines, so the
     network is stable for each setting.
   - The lines 0, 2, 4, 6 get the left input and play on the left, the
     others on the right. Each channel adds its four lines with the signs
     of another row of a Hadamard matrix. The center and the low frequency
     channel stay silent, as for 3D sounds (ADR 0013).
   - A gain at the input of the lines gives the echoes of an impulse on
     both sides the energy of the impulse with no damping, so a longer
     decay is not louder. This gain and the filters are before the lines and
     not after them, so that a change of the settings (ADR 0015) keeps the
     level of the tail that plays.
3. A value below 1e-9 (-180 dB) that would stay in the reverb becomes 0.
   So no value is subnormal, which would make the math slow, and a tail
   ends in exact silence: the bus then does no work. An input that is not a
   number or is above 1e6 counts as 0, so that it does not stay in the
   lines.
4. The work memory is for the largest room and the longest pre-delay at
   the sample rate of the context, whatever the settings are. A later
   snapshot can so change them with no allocation. It is about 1.15
   seconds of one channel: 215 KiB at 48 kHz for each reverb.
5. A table `[bus.NAME.sends]` has one key for each target bus, with the
   level in dB (-96 to 24). A send takes the sound of the bus after its
   filters, its reverb and its volumes, so a bus that goes quieter also
   goes quieter in the reverb, and the room stays in balance. The sound
   still goes to the parent. The master bus cannot have sends.
6. A send can go to each other bus, also to a parent, but a path along
   parents and sends must not come back to its start: that is an error. So
   there is an order of the buses where each parent and each target of a
   send comes before the buses that go to it. It replaces the order of ADR
   0010, point 2; the block goes through the buses from the last to the
   first as before, and no send is one block late.
7. A ducking rule is a table `[[ducking]]` with `when` and `target` (bus
   names), `amount_db` (0 to 96, no default), `attack_ms` (0 to 10000,
   default 100) and `release_ms` (0 to 10000, default 500). A mix has at
   most 64 rules. The two buses must not be the same, and none can be below
   the other: the sound of `when` would make itself quieter.
8. A bus plays while the voice of an instance plays on it or on a bus below
   it. A paused instance, one that fades out after a stop, one that waits
   for its stream and one with no sound do not count. The rule uses the
   state of the instances and not the level of the sound, so a pause
   between two words does not bring the music back.
9. Each rule has a level from 0 to 1 that moves to 1 over the attack and to
   0 over the release, in a straight line in dB. A rule that turns around
   goes on from its level. `rkau_context_update` moves the levels by its
   game time, but by 100 ms at most: the output needs the same time for its
   ramp, so after a frame that took 1 s, the next update would find the
   output far behind the rule, and the volume would jump. Of the rules with
   one target, the largest reduction counts; they do not add up. Each
   change goes to the audio thread as a volume of its own, next to the
   volume of the mix file, with a straight ramp over the time that the
   level moved, at least 5 ms. A fall takes the time of the rule that sets
   the volume, a rise the one of the slowest rule of the target. So the
   volume follows the attack with no steps between the updates, and an
   attack of 0 does not click. An update with no change sends nothing.
   The ducking commands come after the ones of the instances; when the
   command queue had no room for all of them, the next update sends the
   ones that wait first, once. A change that waits adds its time to the
   ramp of the next one.

## Consequences

- A pause of a bus stops its voices and so its sends, but the tail of the
  reverb plays on, as the filters do (ADR 0010, point 5). A pause of the
  bus with the reverb does not stop the sends of other buses to it.
- The all-pass filters ring for about 0.1 s, so a decay below about 0.15 s
  is longer than its setting.
- A pause of the bus `when` also ends the ducking. A game that pauses all
  sound and updates with its time at 0 keeps the levels for the resume,
  other than the ones of a rule with a release of 0.
- The music goes back up at the first update after the dialog ended, not
  before its end.
- The volume between two updates is a straight line in gain and not in dB.
  With 2 dB between two updates, the two lines differ by less than 0.1 dB.
- After an update with a long game time, the ducking is late by the time
  over 100 ms, and the next update can still jump by the part of those 100
  ms that the output did not play yet: 2 dB for 12 dB in 500 ms. In a game
  with less than 10 updates in a second, the attack and the release take
  longer than their settings.
- The room size, the pre-delay and the levels of the sends are constant for
  now (amended 2026-12-16: snapshots change the decay and the damping, ADR
  0015).
- Reverb from the level geometry, and impulse response files, are not part
  of this decision.
