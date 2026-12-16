# 13. 3D panning, attenuation, Doppler and cones

Status: accepted (2026-12-15)

## Context

A sound designer wants a sound to come from a place in the game world: it
gets quieter with distance, it pans to the speaker in its direction, its
pitch goes up when it comes nearer fast, and a horn is louder in front
than behind (spec, user stories 10, 50 and 53). The game gives the
listener and the place of each sound; the event file says how the place
changes the sound. The game moves sounds in each frame, so a move must do
no allocation, and a fast move must not click.

The choice is hard to change: the space of the game (handedness and the
default directions), the keys of the event files, the pan law, and the
formulas of the distance, cone and Doppler values decide what each game
hears, and hosts build on them.

## Decision

1. The space is right-handed: right is forward × up. The default listener
   is at 0,0,0, looks to -Z, and has +Y up, as in OpenGL and glTF.
   Distances and speeds are in the units of the game.
2. An event with a table `[events.NAME.spatial]` is a 3D event; an event
   with no such table is 2D and does not pan. The keys are
   `min_distance`, `max_distance`, `attenuation`, `doppler`,
   `cone_inner_degrees`, `cone_outer_degrees` and `cone_outer_volume_db`.
3. `rkau_listener_set` sets the place, the forward and up directions and
   the velocity of the one listener of a context; it applies at the next
   `rkau_context_update`. The library makes forward unit length and turns
   up to 90 degrees from it. Forward and up both zero give the default
   directions, so a struct set to zero works; one of them zero, parallel
   directions, directions so near to parallel that the part of up at 90
   degrees to forward is less than a millionth of up (the rounding would
   decide the up direction), and values that are not finite give
   `RKAU_ERROR_INVALID_ARGUMENT`. `rkau_instance_set_position` sets the
   place, velocity and forward direction of an instance. Like
   `rkau_instance_set_param`, it applies at once before the start and at
   the next update after it. A new instance is at 0,0,0 and does not move.
   There are no new result codes.
4. The pan law keeps constant power: the squares of the channel shares
   add to 1. Stereo pans by the left-right part s of the direction (on
   the horizontal plane of the listener) with the angle (s + 1) * 45
   degrees: left = cos, right = sin, so a sound behind sounds like its
   mirror in front. 5.1 and 7.1 pan between the two nearest speakers on
   the circle with the angle part * 90 degrees: front left and right at
   30 degrees, 5.1 back at 110 degrees, 7.1 side at 90 and back at 150
   degrees. No 3D sound goes to the center or the low frequency channel,
   which stay free for dialog and effects. A sound in front plays 3 dB
   quieter on each side than a 2D sound, which plays at full level on
   both sides.
5. The part of the direction that is not horizontal spreads the sound to
   all used speakers with equal power: share² = flat * pan share² +
   (1 - flat) / speakers, where flat is the horizontal length over the
   full length. A sound straight above, below or at the listener plays
   equally on all used speakers. A stereo sound file plays its mono mix,
   (left + right) / 2, before the pan.
6. `attenuation` is "inverse" (the default: min_distance / distance, 1
   inside min_distance, and the value of max_distance after it, as the
   "inverse distance clamped" model of OpenAL), "linear" (from 1 at
   min_distance to 0 at max_distance) or a list of 1 to 64 points
   [distance, dB], dB from -96 to 0, with a straight line in dB between
   them and the first or last value outside them. `min_distance` (1) and
   `max_distance` (100) have no use with points, so they are an error
   there.
7. `doppler` (0 to 10, default 1; 0 is off) scales the velocities in the
   formula of OpenAL: ratio = (c - doppler * v_listener) / (c - doppler *
   v_source), with each velocity along the line from the source to the
   listener. c is `speed_of_sound` of the context description (343 when
   it is 0). The ratio stays from 0.5 to 2, and the sum of the random
   pitch, the curves and the Doppler pitch stays from -24 to +24
   semitones, so the read speed of a stream stays in its old limits. The
   formula has no meaning at or past the speed of sound: a source that
   comes nearer that fast gives 2, a listener that goes away that fast
   gives 0.5, and both at once give 1.
   Velocities come only from the host.
8. The cone: inside half of `cone_inner_degrees` around the forward
   direction of the source the volume does not change; outside half of
   `cone_outer_degrees` it is `cone_outer_volume_db`; between them it
   moves in a straight line in dB. 360 degrees (the default) is no cone. A
   source with no forward direction, or a listener at the source, gets
   the full volume.
9. The game thread computes the shares, the distance and cone volume and
   the Doppler pitch in `rkau_context_update`, and sends them only when a
   value changes, so a still scene sends nothing. The mixer moves each
   share and the volume in a straight line over 5 ms, as the other voice
   values; the Doppler pitch applies at the next render block. A voice
   filter of a curve runs before the pan. The steal rules and
   `stop_quietest` use the volume with the distance and the cone, but not
   the pan.

## Consequences

- A 3D event needs no code change to become 2D or the other way: the
  table decides, and the game can set the place of a 2D instance with no
  effect.
- A fire-and-forget 3D sound needs its handle until the game sets its
  place in the same frame.
- A sound that passes through the head of the listener changes side over
  the 5 ms ramp.
- More than one listener (split screen), HRTF, and curves that the
  distance drives (for example a low-pass for air) are not part of this
  decision.
