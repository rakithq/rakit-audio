# 27. Interactive music

Status: accepted (2026-12-22)

## Context

A looped sound event can play music, but it cannot follow the game: layers
that come in, sections that change on a bar, and a beat that the game can
use. Game code cannot add this from outside. It runs on the game thread, some
milliseconds early or late, and the mixer works in blocks: two plays from the
game thread can start in two blocks, and a wait for the next bar ends at the
wrong frame.

The player also hears the music later than the mixer makes it. The audio
device has a buffer, and a TV or Bluetooth headphones add much more.

The choice is hard to change: the functions are part of the C API, the keys
are part of the event files, and composers cut their files by these rules.

## Decision

### A piece of music

1. Music is a new thing in the event files, `[music.NAME]`, and not a kind of
   sound event. A piece of music has sections, and a section has layers. A
   layer is one sound file.
2. A context plays one piece of music at a time. So the functions need no
   handle.
3. The keys of a piece:
   - `bpm`: beats per minute, from 20 to 400. Required.
   - `beats_per_bar`: a whole number from 1 to 16. The default is 4.
   - `bus`: as for a sound event.
   - `load`: as for a sound event, but the default is `stream`.
   - `volume_db`: from -96 to 24. The default is 0.
   - `params`: number parameters, as for a sound event.
   - `sections`: from 1 to 32 tables. The first one is the start section.
4. The keys of a section:
   - `bars`: its length, a whole number from 1 to 1024. Required.
   - `layers`: from 1 to 8 tables. Required.
   - `change_at`: when the music can go to this section: `bar` (the default),
     `beat`, `end` (the end of the old section) or `now`.
   - `fade_in`: seconds, 0 by default, when the section starts.
   - `fade_out`: seconds, 0.4 by default, when the music leaves the section
     before its end.
   - `loop`: with `false`, the section plays once, and then the music ends.
   - `next`: the section that follows with no gap. The section plays once, and
     again only when `next` cannot start yet.
   - `bpm` and `beats_per_bar`: another tempo for this section.
5. The keys of a layer are `sound` (required), `volume_db`, and `curves` with
   the target `volume_db`.
6. A section takes at least 0.25 seconds, the shortest loop of a stream.

### The length of a section

7. The event file gives the length in bars, and the library does not take it
   from the sound file. So a file can go on after the last bar. That part is
   the ending of the layer ([ADR 0025](0025-loop-ending.md)): it plays when
   the music leaves the section at its end.
8. The length in frames is `bars` x `beats_per_bar` x 60 / `bpm` x the sample
   rate of the files, rounded down to a whole frame one time. Each pass has
   this length. The beats of a pass count from its first frame, so the
   rounding does not add up over the beats. Music programs round the length of
   an export up or down. With the lower number, such a file is never one frame
   too short, which would click.
9. The loop points of a music file have no meaning, and its markers give no
   notification.
10. A file that is shorter than its section plays silence up to the end of the
    section, with a warning.
11. All layers of a section have one sample rate: the one of the first layer
    that can play. A layer with another rate would need another rounding, and
    would leave the others after some passes. The section plays without it,
    with a warning.

### Together to the exact frame

12. Each layer is an instance with no event. It uses the same voices, streams
    and commands as the sound events, so the mixer needs no second way to
    play a sound.
13. The start command of a layer puts its voice into the mixer, where it waits.
    When all layers of the section are there, one more command starts them all
    in the same frame. So a stream that opens late, or a full command queue,
    cannot split a section.
14. All layers of a piece go to one bus, so a bus pause holds and resumes all
    of them in the same block. A layer cannot be paused alone. The bus of a
    piece that plays changes only at the next start of a section.
15. A stream block that comes late gives silence in its layer, as for each
    stream. But the layer then goes on at the place where the other layers are,
    and not where it stopped. The voice reads the missed frames with a limit
    for each block, so that a long delay does not make one render call slow.
16. The layers of the music always have real voices, also when they are
    silent. Sound events become virtual first. The voices, and the decoders of
    layers in memory, count against the limits of the context.

### Section changes

17. `rkau_music_play` starts a section, or changes to it by its `change_at`. A
    call for the section that plays does nothing, and cancels a change that
    waits. When more calls come before the change, the last one wins. It works
    in the same way from one piece to another.
18. The game thread opens the streams of the new section at the call. The
    audio thread finds the bar line itself, and cuts its block there. When the
    files are not ready, the old section plays on, and the change comes at the
    next bar, beat or end, so there is no gap. Only after a section with
    `loop = false` the music is silent until the files are ready: that section
    must not play two times. A section that needs the room of music that fades
    out waits for it. Music on a paused bus does
    not get to a bar line, so a section on a bus that is not paused starts at
    once then: a pause menu can have its own music.
19. The new section starts at its first bar, at full volume. The old one fades
    out under it. At the end of a section, the old one plays its ending. The
    section `next` opens as soon as the section before it starts, and a call
    of the game goes before it.
20. `rkau_music_stop` fades the music out at once. So does
    `rkau_bus_stop_all` for the bus of the music.

### The beat

21. `rkau_music_get_beat` gives the beat that the player hears at a time of a
    clock of the host. The context gets the clock from the host, because the
    game must use the same one for its input. With no clock, only this function
    does not work. The library puts a straight line through the times of the
    render calls, because a device asks a little early or late: with calls of
    10 ms or more, up to 10 ms early or late and spread evenly, the beat is
    less than 3 ms wrong. The line has the slope of the sample rate, and each
    call moves it by a small part. A call that comes right after the end of the
    one before it does not count: the device takes one buffer in some calls. So
    each render call reads the clock at its start and at its end.

    After a break of the device, the calls are away from the line to one side.
    A new line starts after two calls that are more than 50 ms away, or after 16
    calls or more that are further away than chance tells. One late call is no
    break when the calls after it get near the line again, each in half the time
    that its frames play or less: the device had enough frames for that time.
    Calls that come later and then sooner again in five seconds are a slow wave.
    After it, a change that is not more than 50 ms and not more than about two
    times the wave starts no new line. The line then needs some seconds for it,
    or up to 20 seconds with calls of 4096 frames. This limit goes away slowly
    over the next 1024 calls. The last four lines stay, so the frames from before
    a break keep their beat.

    The answer also has the section that waits for its start, so that a game
    can show the change before the player hears it.
22. The game asks for the beat. A notification for each beat would come when
    the mixer makes it, before the player hears it.
23. `rkau_context_set_output_delay` sets the time between the mix and the ear.
    The host knows the device, and the player can correct the rest. The library
    adds the look-ahead of the limiter itself. The audio thread keeps the last
    32 places where the music started, stopped, paused or changed, so the beat
    is right while the player still hears the old section.
24. A sound event with the key `start_at` starts at the next `bar`, `beat`,
    `half_beat` or `quarter_beat` of the music. With no music, or with `now`,
    it starts at once.

    The voice waits in the mixer at its first frame, as the layers of a section
    do, and starts at the first output frame that is not before the line. This is
    the same frame as for a new section on that line. The step from an output
    frame to a frame of the file is rounded down when the two sample rates are
    not the same, so this frame can be one after the exact one.

    The start of a section is a line of each kind, so a sound that waits starts
    there when the music changes. When the music stops, or its bus pauses, no line
    comes, and the sound starts at once: a late sound is better than one that
    never comes. Only a sound that is in a pause itself waits, for the first line
    after its pause, because a start between two lines is not in time.

### Reload

25. After a reload, volumes, curves, `fade_out` and `change_at` apply at once.
    Files, the tempo, `bars`, `fade_in` and the bus apply when a section starts
    again. A layer that gets another file plays its old file up to then, with
    the new volume and curves. `loop` and
    `next` apply at once too, because they tell what comes after the pass that
    plays. A section that waits for its start opens again with all new values.

### Not used

- Music as a sound event with more keys. An event has variants, random values,
  instances and 3D places, and none of them fits music.
- One file for a section with all layers in its channels. The mixer plays mono
  and stereo files, and a composer would need special tools.
- The length of the file as the length of the section. It leaves no place for
  an ending, and an encoder can add some frames.
- One voice that mixes all layers itself. It would need its own streams,
  curves and fades next to those of the instances.
- A resampler for a layer with another sample rate. The composer can export the
  file again.
- An own thread for the music clock.

## Consequences

- A change needs streams for two sections at one time. With 4 layers in each,
  it takes 8 of the 16 default streams. The load of a piece that needs more
  than the context has gives a warning.
- The library keeps the start of the ending of each stream layer in memory: 0.43
  seconds with the default stream blocks, 160 KB in stereo.
- The layers of the music use voices of `max_voices`, also when they are
  silent.
- A section whose length is not a whole number of frames is up to one frame
  shorter than the tempo tells: at 48 kHz, 0.02 milliseconds for each pass.
- The first play of an Ogg Vorbis stream in music reads the end of its file for
  its length, so it starts some updates later.
- The game must give a clock and a delay for the beat. Section changes, layers
  and accent sounds need neither.
