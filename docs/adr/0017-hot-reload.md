# 17. Hot reload: the game names the changed file, and the sounds that play go on

Status: accepted (2026-12-16)

## Context

A sound designer wants to change a volume, a filter or a sound file and hear
the change while the game runs (spec, user story 27). A wrong edit must not
stop the sound or the game.

The core of the library does not call the operating system
(coding-conventions.md), so it cannot watch files. The file interface has only a load and a
release, and it is the same one for a game with its own package files.

The audio thread uses the sound data and the bus graph with no lock, and it
must never allocate or wait (ADR 0005). ADR 0010 sends one bus graph to it and
has no way to get it back.

## Decision

1. The game calls `rkau_file_changed` with the path of a file that changed.
   The library compares it, byte for byte, with the paths of its mix file, its
   event files and its sound files, and loads the file again in that call. The
   next `rkau_context_update` sends the changes to the audio thread. A path
   that names no file of the context does nothing. The name of the function
   says what the game tells, not what the library does, and it is the same as
   in Rakit UI (`rkui_file_changed`): the one exception to the name pattern of
   c-api-rules.md, rule 2.3.
2. A load makes all its new data first, and replaces the old data only when
   nothing can fail any more. So a file with an error, a file that the host
   cannot give, or no memory changes nothing. The diagnostics callback gets
   each error with its file, line and column, as at the first load.
3. Names keep their ids. The library remembers each event, bus, snapshot and
   parameter name that it gave an id. A name that is gone gives
   `RKAU_ERROR_NOT_FOUND`, its id stays valid but does nothing, and the id
   works again when the name is back. The game does not have to find its ids
   again, also not after a wrong edit that it takes back.
4. The values of an event apply to the instances that play: volume, pitch,
   curves, parameters, bus, priority, fade out and 3D settings. The keys that
   say what plays and how it starts apply from the next play: the sound lists,
   `pick`, `load`, `loop`, `fade_in`, `max_instances` and `at_limit`. An
   instance does not change between 2D and 3D.
5. A random volume or pitch keeps its place in its range: an instance that
   got a value at one quarter of the old range has the value at one quarter
   of the new one. So a save with no change of the range changes nothing, and
   a new range moves each sound to a value inside it.
6. A changed sound file is a new sound beside the old one. The next play uses
   the new one, and the old one stays in memory until the last instance that
   plays it ends. A stream opens its file at each play, so it needs nothing
   but the kept start of its ending ([0025](0025-loop-ending.md)). A
   sound file that was missing or broken has no place in its events. When the
   game gives its path, all event files that name it load again.
7. A changed mix file makes a new bus graph. The audio thread moves the state
   of each bus with the same name from the old graph to the new one when it
   takes the new one: volumes, filters, sends, limiter, pause. Each value then
   ramps to its new one. The voices move to the same bus names; a voice on a
   bus that is gone moves to the master bus.
8. The old and the new graph share the memory of a reverb, so its echoes play
   on. A new `room_size` or `pre_delay_ms` needs new memory, and its echo
   starts again. The input of the new reverb fades in over 5 ms, because its
   first echoes come after the fade of point 9.
9. When the way of the sound through the buses changes, the sound can jump:
   a bus or a send that is gone, another parent, and a reverb or a limiter
   that comes or goes. Then the mixer fades the whole output out over 5 ms,
   takes the new graph, and fades it in over 5 ms. While it fades out, it
   applies no other command, because the later commands name the buses of the
   new graph. A new bus or a new send needs no fade: the send ramps in.
10. The mixer counts the graphs that it took in an atomic value. The game
    thread releases an old graph at an update when the count says that the
    audio thread has a later one. The audio thread never releases memory.
11. The desktop helpers have an optional watch (`rkau_desktop_watch`). Its file
    interface records the time of change and the size of each file before its
    first read, and `rkau_desktop_watch_poll` gives the paths whose state is new
    and stayed the same for 100 ms, because an editor can write a file in more
    than one step. A later read does not take the report back, because the
    library can read a sound file for one event while another one still has the
    old sound. The watch knows no context: the game gives each path to
    `rkau_file_changed`. So a game can use its own watch, and the watch can
    serve other files.

## Consequences

- A reload allocates on the game thread. The render and an update with no
  change still allocate nothing, also after a reload.
- A game pays for the watch only when it makes one. Each poll asks the
  operating system for the state of each recorded file.
- The fade of point 9 is a short gap of about 10 ms in all sounds. The change
  of a volume, a filter or an effect setting has no gap.
- Memory grows by the old sounds that still play. The names that a file had
  once, and the decoder tables of each different Vorbis encoder setup, stay
  until the context is destroyed.
- A first load that fails leaves nothing to load again: the game loads that
  file again itself.
- An event name is in one event file at a time. To move an event to another
  file, save the file that loses it first.
