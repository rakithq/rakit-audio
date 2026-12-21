# 22. Player volume, bus stop and instance pause

Status: accepted (2026-12-21)

## Context

The mix file sets the volume of each bus, and the game could only pause a bus
and turn snapshots on. Three things that most games need had no function:

- a settings screen with a volume slider for the music, the game sounds and
  the user interface,
- the end of a level: all sounds of the game world stop, and the music plays
  on. The game had to keep the handle of each sound,
- one sound that waits while the others play on, for example the engine of a
  machine that the player turned off for a moment.

A player volume meets three other writers of the volume of a bus: the mix file
with its reload (ADR 0017), the snapshots (ADR 0015) and the ducking (ADR
0014). A slider that writes the same value would undo them, or they would undo
the choice of the player.

## Decision

### The player volume (`rkau_bus_set_volume`)

1. A bus has a volume of its own for the player, next to the one of the mix
   and the one of the ducking. The output of the bus is multiplied by all
   three. So each writer has its own value, and no order between them
   matters.
2. It is a gain from 0 to 1, with 1 at the start. A player can only make a
   bus quieter: the mix file is the place to make one louder, and a gain above
   1 would push the mix into the limiter. 0 is full silence, which a value in
   dB cannot give.
3. The library does not choose the curve of a slider. A slider that gives its
   position as the gain feels wrong, as half of a gain is only 6 dB. The docs
   and the sample use the square of the position: 12 dB at the middle, and
   smaller steps at the low end. A curve in dB with a floor needs an extra
   rule for silence.
4. A change moves in a straight line over 20 ms, and not over the 5 ms of the
   other bus ramps. A slider that the player drags gives a new value in each
   frame. With a ramp that is longer than a frame at 60 frames per second, the
   changes join to one smooth line; with a shorter one, the volume stops and
   starts again 60 times in a second. The time does not come from
   `rkau_context_update`, because a settings screen can run with the game time
   at 0.
5. The volume belongs to the name of the bus, as the pause does. It stays over
   a reload of the mix, also for a bus that goes away and comes back, and a
   bus that comes back starts at it with no ramp. The library does not save
   it: a game has its own settings file.
6. It counts for the choice of the voices (ADR 0016). So with the volume 0,
   the sounds of the bus are virtual: they need no voice, they play on, and
   they duck no other bus. They fade out over the 5 ms of a change to virtual,
   before the 20 ms of the bus end. A player who turns the dialog off hears the
   music at its full level. A stream keeps its voice, so the ducking asks for
   the volume of its bus too, with the limit of -80 dB of the virtual voices.
7. `rkau_debug_get_bus_levels` gives it in a new last field, `player_volume`.
   There is no other function that reads it: the game knows what it set.
8. It works on the sends of the buses below too. A send goes from its bus
   straight to its target, past the parents of the bus. The volume of a parent
   in the mix file does not change it, as before. But a player who turns the
   game sounds off must not hear the echoes of the steps. So a send takes the
   player volume of each parent that it goes past, and of no parent that its
   target is below too, because that one works on the target already.
   A sound that leaves a parent by a send and comes back below it by another
   send takes the player volume of that parent each time.

### The bus stop (`rkau_bus_stop_all`)

9. It stops the instances of the bus and the buses below it at the time of the
   call, as `rkau_instance_stop` does for each one, with the same fade
   argument. A sound that plays after the call is not stopped, so a game can
   stop a level and start the next one in one frame.
10. An instance that fades out already never gets a longer fade: the end that
    comes first counts. Else a long fade of the bus would bring back a sound
    that the game stopped at once in the same frame. The audio thread decides
    which one ends first, because only it knows how much of a fade is left: the
    game time can stand or run slower.
11. The effects of the bus play on, so the echoes of a reverb die away. To cut
    a reverb would click, or need a fade of its own. A game that wants silence
    can turn the player volume or a snapshot of the reverb bus down.
12. The id of a bus that a reload removed is not an error, and stops nothing:
    the instances of that bus play on another bus then.

### The instance pause (`rkau_instance_set_paused`)

13. An instance has a pause of its own, apart from the one of its bus. It
    plays only when both are off. So a pause menu that pauses and resumes a
    bus does not start a sound that the game paused itself.
14. The pause works as the one of a bus (ADR 0010, ADR 0016): the voice ramps
    out over 5 ms and keeps its position, no frame of the sound is lost, and
    the instance is virtual, gives its voice away (but a stream keeps it) and
    ducks no bus. It counts for `max_instances`, because it is still there for
    the game. A stop ends it at once.
15. When one of the two pauses ends in the same update in which the other one
    starts, the voice makes no sound: only a voice that played ramps out.
16. A sound that is paused before its first frame waits there, and starts with
    no ramp at the resume: a ramp would cut its attack.

## Consequences

- The volume of a bus in the debug data is its real level: a meter shows the
  silence of a bus with the player volume 0. The player volume next to it
  tells why.
- A bus with the player volume 0 makes no new echoes: its sends (ADR 0014) and
  the ones of the buses below it are silent.
- A volume that changes in the same update as a reload of the mix moves over
  5 ms, as each value that the new mix takes over.
- A stop of the master bus stops all sounds, also the music.
- A game that wants to resume a sound must keep its handle.
- A curve for the player volume, or a volume above 1, can come later with no
  break.
