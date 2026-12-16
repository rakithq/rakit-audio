# 16. Virtual voices: the game thread chooses the sounds that are heard

Status: accepted (2026-12-16)

## Context

A big fight can have hundreds of sounds, and a mixer can play about a
hundred in its time. Before this change, a play with no free voice took the
voice of an instance with a lower priority, and that sound ended, also when
it was a loop that the player would hear again some seconds later. The spec
wants up to 1,024 more sounds that keep their time and make no sound until
they are loud enough (user story 66).

The meaning of `max_voices`, `max_instances`, `priority` and the state
"virtual" is hard to change, because each game sets its limits with them.
The audio thread must never allocate or wait (ADR 0005).

## Decision

1. Each playing instance has a voice, real or virtual. `max_voices` is the
   most real ones, and `max_instances` is the most of both, so there is no
   new setting. A play fails with `RKAU_ERROR_POOL_FULL` only when no
   instance is free, or when a stream finds no free stream or no voice. This
   replaces the voice steals of ADR 0005 and ADR 0010 to 0013: a sound no
   longer ends because another one needs its voice.
2. Each `rkau_context_update` chooses the real voices again: the highest
   priority first, then the loudest, then the oldest. A sound with a higher
   priority always comes first, also when it is quieter, because the priority
   is the word of the sound designer. A sound below -80 dB is virtual also
   when voices are free: nobody hears it, and it would cost time.
3. The volume is what the player hears: the volume of the instance with its
   curves, distance, cone and fades, and the volumes of its bus and the buses
   above it with the snapshots and the ducking. When one of these buses has
   sends, the loudest way to the output counts: a sound whose echo alone is
   heard keeps its voice, or the echo would stop. A sound on a paused bus is
   silent. A fade in counts at its full volume for the limit of -80 dB, or it
   would never start.
4. A real voice counts 3 dB louder than it is, so that two sounds of about
   the same volume do not take turns at each update.
5. A virtual sound acts as a playing one: its position, loops, fades and
   parameters move on (on a paused bus, the position waits), it gives its
   markers and its "ended" notification, and it counts for the instance
   limit. It does not start the ducking, because the player does not hear the
   line that the music would make room for.
6. A stream is always real. To come back at a position, it would have to find
   that position in its file again and wait for the host, and the sound would
   come late.
7. A voice that becomes virtual fades out over 5 ms, and one that becomes real
   fades in over 5 ms, as a pause (ADR 0010). The fades are one value that
   moves up or down, so a sound that turns back in the middle of a fade does
   not click. For a sound with a filter, the fade comes after the filter,
   because a filter still gives sound when its input is silent. The fade of a
   bus pause is at the same place now. A sound that starts with a real voice
   has no fade: its attack stays.
8. The mixer has one voice for each instance, at the same index. A virtual
   voice only moves its position, by its step times the frames of the block:
   the same fixed-point numbers as a real one, so the sound comes back at
   exactly the frame that it would have. The step goes through an atomic
   value for each voice and not through the queue, so that the pitch of a
   thousand virtual sounds can change at each update.
9. A decoded sound starts at any frame at no cost. IMA ADPCM starts at the
   block that has the frame. A Vorbis file gets a table at load with the
   places of its pages. A start goes to the page before the frame, steps
   over its packets with no decode, and decodes only the two packets that
   make the frame.
10. Vorbis files with the same encoder settings share their decoder tables,
    and the memory of a decoder (`max_decoders`) belongs to a real voice
    only. A sound whose voice becomes virtual gives its memory back when the
    mixer tells that its fade out is over. A Vorbis sound that waits for this
    memory starts at its first frame after it; it does not lose its attack.
    A sound on a paused bus keeps its memory, unless another sound needs it.
    With its memory, it plays on at the resume with no new start, so the
    resume of many sounds costs no more than a usual block. A sound that is
    played on a paused bus starts at the resume, so it does not lose its
    attack while it waits for this memory; many such sounds cost as much as
    the same number of plays in one update.
11. An instance that the limit of its event stops for a new one comes after
    all others of its priority: its fade out plays only when no sound needs
    the voice, also not a new one whose fade in starts at silence.

## Consequences

- The choice looks at all instances at each update. It sorts only as much as
  it needs (a partial selection), with no allocation.
- For up to 5 ms after a change, the mixer plays more voices than
  `max_voices`: the ones that fade out. A change of many voices in one
  update also decodes some packets for each sound that comes back.
- The choice uses the volumes of the buses of the last update, so a snapshot
  or the ducking changes it one update later.
- A paused game has no real voices but its streams, so the menu sounds
  always find one.
- The state of an instance can go from "playing" to "virtual" and back. A
  game that asked for "playing" to find out if a sound is alive must ask for
  "not ended".
- `max_voices` is now a limit of the processor time and `max_instances` a
  limit of the sounds of the game. A game that set `max_instances` for the
  voices only should set it higher.
- Streams with an index of their packets could become virtual too. A later
  change can add this with no change of the API.
