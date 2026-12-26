# Event files

An event file tells the library which sound events a game can play, and how
each one sounds. A sound designer writes it, and the game plays an event by
its name (`rkau_event_find`, `rkau_event_play`). It can also have pieces of
[music](#music). The game loads each event file with `rkau_event_file_load`;
a context can load more than one.

An event file is a TOML 1.1 file with no dates
([adr/0007-event-and-mix-data-in-toml.md](adr/0007-event-and-mix-data-in-toml.md)).
Each event is a table in the table `events`: `[events.NAME]`. An event name
can be in only one event file of a context. All keys of an event are
optional. The examples on this page are parts of
[tests/docs/data/events.toml](../tests/docs/data/events.toml), which the
tests load with no warning.

## A simple event

<!-- example: tests/docs/data/events.toml#beep -->
```toml
[events.beep]
sounds = ["sounds/beep.wav"]
bus = "ui"
```

The paths in `sounds` are relative to the folder of the event file, and use
`/` between folders. The file interface of the game gets each path, with the
folder of the event file in front of it.

## Variants and random values

<!-- example: tests/docs/data/events.toml#footstep -->
```toml
[events.footstep]
sounds = ["sounds/step_stone_1.wav", "sounds/step_stone_2.wav"]
pick = "random_no_repeat"
volume_db = [-4, 0]
pitch_semitones = [-1, 1]
bus = "sfx"
max_instances = 4
at_limit = "stop_quietest"
fade_out = 0.05

[events.footstep.params.surface]
values = ["stone", "grass"]

[events.footstep.params.speed]
range = [0, 10]
default = 2
smoothing = 0.5

[events.footstep.sound_sets]
param = "surface"
grass = ["sounds/step_grass_1.wav", "sounds/step_grass_2.wav"]

[[events.footstep.curves]]
param = "speed"
target = "volume_db"
points = [[0, -12], [10, 0]]
```

Each play picks one of the `sounds` of the event, the variants, and gets a
random volume and pitch from the ranges. The game parameters `surface` and
`speed` change the sound: the sound set of `surface` gives other variants
on grass, and the curve makes faster steps louder.

## Loops, priority and 3D sound

<!-- example: tests/docs/data/events.toml#engine -->
```toml
[events.engine]
sounds = ["sounds/engine.wav"]
loop = true
fade_in = 0.2
fade_out = 0.5
priority = 200
bus = "sfx"

[events.engine.params.rpm]
range = [800, 6000]

[[events.engine.curves]]
param = "rpm"
target = "pitch_semitones"
points = [[800, 0], [6000, 12]]

[[events.engine.curves]]
param = "rpm"
target = "low_pass_hz"
points = [[800, 2000], [6000, 12000]]

[events.engine.spatial]
min_distance = 2
max_distance = 60
attenuation = "inverse"
doppler = 1
```

The car engine loops until the game stops it, and fades in and out. Its
`rpm` parameter makes the pitch higher and the sound brighter. The `spatial`
table makes it a 3D event: it pans to its place from the listener, gets
quieter with distance, and its pitch changes when it moves (Doppler pitch).

<!-- example: tests/docs/data/events.toml#alarm -->
```toml
[events.alarm]
sounds = ["sounds/beep.wav"]
loop = true
bus = "sfx"

[events.alarm.spatial]
attenuation = [[0, 0], [5, -6], [40, -40]]
cone_inner_degrees = 90
cone_outer_degrees = 220
cone_outer_volume_db = -18
doppler = 0
```

The alarm gets quieter along a list of points, and is quieter behind it
than in front of it (a sound cone).

## Load modes

<!-- example: tests/docs/data/events.toml#music -->
```toml
[events.music]
sounds = ["sounds/music.wav"]
load = "stream"
loop = true
fade_in = 1
fade_out = 2
bus = "music"
```

<!-- example: tests/docs/data/events.toml#line -->
```toml
[events.line]
sounds = ["sounds/line.wav"]
load = "decoded"
bus = "dialog"
max_instances = 1
at_limit = "stop_oldest"
```

The music comes from its file in blocks while it plays, so it uses little
memory. The line of dialog decodes at the load, and a second play of it
stops the first one.

## The keys of an event

| Key | Value | Default |
| --- | --- | --- |
| `sounds` | A list of paths: the variants of the event. | No sound. |
| `pick` | `random`, `random_no_repeat` or `sequence`. | `random` |
| `volume_db` | A number, or a list `[min, max]` for a random value of each play. From -96 to 24. | 0 |
| `pitch_semitones` | A number, or a list `[min, max]`. From -24 to 24. | 0 |
| `start_at` | `now`, `bar`, `beat`, `half_beat` or `quarter_beat`: where in the music the sound starts. | `now` |
| `fade_in` | Seconds, 0 or more. | 0 |
| `fade_out` | Seconds, 0 or more. | 0 |
| `loop` | `true` or `false`. | `false` |
| `loop_start` | The first frame of the loop: a whole number, 0 or more. | With no loop key, the loop of the sound file. Else its first frame. |
| `loop_end` | The frame after the last one of the loop: a whole number, 1 or more. | With no loop key, the loop of the sound file. Else its end. |
| `loop_exit` | `pass_end` or `now`: how the sound leaves its loop. | `pass_end` |
| `loop_exit_fade` | Seconds of the crossfade of `now`, from 0 to 1. | 0.01 |
| `priority` | A whole number from 0 to 255. | 128 |
| `max_instances` | A whole number, 0 for no limit. | 0 |
| `at_limit` | `skip`, `stop_oldest` or `stop_quietest`. | `skip` |
| `load` | `compressed`, `decoded` or `stream`. | `compressed` |
| `bus` | The name of a bus of the mix file. | `master` |
| `params` | A table of game parameters, at most 8. | None. |
| `curves` | A list of tables, at most 16. | None. |
| `sound_sets` | A table. | None. |
| `spatial` | A table. With it, the event is a 3D event. | 2D. |

### `sounds` and `pick`

`sounds` is a list of the variants of the event. Each new play picks one of
them with the way of `pick`:

- `random`: any variant, also the last one again.
- `random_no_repeat`: any variant except the last one.
- `sequence`: the variants in the order of the list, then again from the
  first.

The random values come from one random number generator of the context, with
the seed `rkau_context_desc.random_seed`: the same seed and the same calls
give the same sound
([adr/0009-random-values-from-one-seeded-pcg32.md](adr/0009-random-values-from-one-seeded-pcg32.md)).
An event with no variant that can play loads and plays no sound.

### `volume_db` and `pitch_semitones`

A number sets the value. A list `[min, max]` gives each new play a random
value in the range. The curves of the event add to these values, and each
sum stays inside the limits of its key.

### `start_at`

A sound on the beat fits the music. With `start_at`, the game plays the event at
any time, and the sound waits for the next bar, beat, half beat or quarter beat
of [the music](#music). It starts on the exact frame. When the sample rate of
the music files is not the one of the output, it can be one frame later (0.02
milliseconds), together with a new section on the same line.

<!-- example: tests/docs/data/events.toml#accent -->
```toml
# A sparkle of a card, always in time with the music.
[events.card_sparkle]
sounds = ["sounds/beep.wav"]
start_at = "half_beat"
```

- With no music, the sound starts at once. A sound that waits also starts when
  the music stops or ends. The music plays from the time that its files are
  ready: a sound that the game plays together with the first section can start
  before it.
- The start of a section is a bar line. So a sound that waits starts there too
  when the music goes to another section.
- A short time is best for a sound that answers a button: at 120 beats per
  minute, a sound with `half_beat` waits at most 0.25 seconds, and one with
  `bar` up to 2 seconds.
- A stop ends a sound that waits, and the player hears nothing of it. After a
  pause of the sound, it waits for the first line after the pause.
- When the bus of the music pauses, a sound on the same bus waits too. A sound
  on a bus that plays, for example of a pause menu, starts at once.
- A sound that waits counts for `max_instances`, and it takes its voice before
  the player hears it, so that it is ready in time. For `stop_quietest` and for
  the choice of the voices, it is as loud as at its start. So with too few
  voices, it can take the voice of a less important or a quieter sound while it
  waits. A sound with `fade_in` starts with no volume, so it takes no voice of
  another sound with the same priority.
- A sound that waits ducks no other sound.

### `fade_in`, `fade_out` and `loop`

`fade_in` is the time from silence to the full volume at the start of each
play. `fade_out` is the time to silence when the game stops the instance
with `RKAU_FADE_EVENT` (`rkau_instance_stop`), and when the instance limit
stops it. Fades are a straight line in volume.

With `loop = true`, the picked variant plays again with no gap, until the
game stops it or [ends its loop](#loop_exit-and-loop_exit_fade). A loop does
not pick a new variant.

### `loop_start` and `loop_end`

Music often has an intro that plays once, and then a part that repeats. The
loop points tell which part: the first pass plays from the start of the sound
to `loop_end`, and each next pass plays from `loop_start` to `loop_end`. The
part after `loop_end` is the ending: it plays once, after the game
[ends the loop](#loop_exit-and-loop_exit_fade). The keys do nothing with no
`loop = true`, and a warning tells so.

Both keys are in frames of the sound file (samples of one channel), as audio
tools show them: at 48,000 Hz, 0.5 seconds are 24000 frames. With only one of
the keys, the loop goes to the start or to the end of the sound.

The sound file can have the loop points itself. The event then needs only
`loop = true`:

- a WAV file: the first forward loop of its "smpl" chunk,
- an Ogg Vorbis file: its comments `LOOPSTART` with `LOOPLENGTH` or `LOOPEND`,
  in frames.

An MP3 file has no loop points of its own: use the keys of the event.

The keys of the event win over the loop points of the file. They apply to all
variants of the event, so variants with different loops must have them in their
files.

The jump is exact to the frame, and the library makes no crossfade: a loop has
no click when the sound at `loop_end` goes on as the sound at `loop_start`
does. A loop start that is not in the sound gives a warning, and the whole
sound loops. A loop end after the sound gives a warning, and the loop ends at
the end of the sound. The shortest loop is 0.25 seconds with the load mode
`stream`, and 0.01 seconds with `compressed` for a file that decodes while it
plays (not a PCM WAV file); for a shorter one, use `decoded`
([adr/0024-start-position-and-loop-points.md](adr/0024-start-position-and-loop-points.md)).

### `loop_exit` and `loop_exit_fade`

A game ends the loop of a sound with `rkau_instance_end_loop`. The sound then
plays its ending once: the part of the file after `loop_end`. So one file can
have the start, the loop and the end of a sound: the last bars of a piece of
music, or an engine that stops. `loop_exit` tells how the sound leaves its
loop:

- `pass_end`: the pass that plays goes on to `loop_end`, and the ending
  follows with no gap. It fits music.
- `now`: the sound crosses over from its place to the start of the ending at
  once. It fits an engine, or a sound that follows a button. `loop_exit_fade`
  is the time of this crossfade. The default of 0.01 seconds is enough for no
  click, and a longer one hides a large change of the sound.

```toml
[events.battle_music]
sounds = ["music/battle.ogg"]
load = "stream"
loop = true
loop_start = 384000
loop_end = 3456000

[events.engine]
sounds = ["sounds/engine.wav"]
loop = true
loop_start = 24000
loop_end = 96000
loop_exit = "now"
loop_exit_fade = 0.05
```

In a crossfade, the sound of the loop and the one of the ending add up in
straight lines. It uses the frames of the sound, so a pitch change makes it
shorter or longer, and it is never longer than the ending.

A sound with nothing after its loop has no ending. With `pass_end`, it ends
after the pass that plays. With `now`, it fades out in the time of
`loop_exit_fade`.

The two keys do nothing with no `loop = true`, and `loop_exit_fade` needs
`loop_exit = "now"`: a warning tells so.

A stream keeps the first part of its ending in memory, so that the ending
comes at the exact frame. All plays of the sound share it. Each looped stream
sound takes the memory of one more ring for it: `stream_blocks_ahead` + 1
blocks of `stream_block_size` bytes (`rkau_context_desc`). With `now`, it also
takes 8 bytes for each frame of `loop_exit_fade` at 48 kHz: 4 KB for the
default, and 375 KB for one second. An event with a `loop_start` and no
`loop_end` takes none
([adr/0025-loop-ending.md](adr/0025-loop-ending.md)). Each looped stream sound
also takes about 4 KB for the places of the MP3 frames of an [MP3 file](#mp3-streams).

### `priority`, `max_instances` and `at_limit`

When more instances play than the context has voices
(`rkau_context_desc.max_voices`), the ones with the highest `priority` get
the voices, then the loudest. The others are virtual: they make no sound,
but their play position moves on, and they get a voice again when one is
free ([adr/0016-virtual-voices.md](adr/0016-virtual-voices.md)).

`max_instances` limits the instances of one event that play at the same
time. Instances that fade out after a stop do not count. `at_limit` tells
what a play at the limit does:

- `skip`: the play does not start, and `rkau_event_play` gives
  `RKAU_ERROR_INSTANCE_LIMIT`.
- `stop_oldest`: the oldest instance fades out with `fade_out`, and the new
  one plays.
- `stop_quietest`: the quietest instance fades out, and the new one plays.
  The volume counts the random volume, the curves, the distance and the
  cone.

### `load`

How the sound files of the event come into memory:

- `compressed`: the file stays in memory, and decodes while it plays. An Ogg
  Vorbis or MP3 file then uses one decoder of
  `rkau_context_desc.max_decoders` while it has a voice. A PCM or float WAV file decodes at the load, and an
  IMA ADPCM WAV file decodes while it plays with no decoder.
- `decoded`: the file decodes at the load. This uses the most memory and the
  least time while it plays.
- `stream`: the file comes in blocks through the stream interface of the
  game (`rkau_context_desc.streams`) while it plays. Use it for music and
  long sounds. A stream always has a voice, and starts when its first blocks
  are read. With no stream interface, the file loads with `compressed`, with
  a warning. An MP3 file with a variable bit rate has some limits as a stream:
  see [MP3 streams](#mp3-streams).

One file with two load modes loads twice.

### `bus`

The bus of the mix file that the sound goes to. An event whose bus is not
in the mix plays on the master bus, with a warning. Before a mix loads, all
events play on the master bus.

### `params`

The game parameters of the event, each a table `[events.NAME.params.PARAM]`.
The game finds a parameter by its name with `rkau_param_find`, and sets it
for the next plays (`rkau_event_set_param`) or for one instance
(`rkau_instance_set_param`). One parameter name has one kind in all event
files.

A number parameter has these keys:

- `range`: `[min, max]`, min less than max. Required.
- `default`: the start value, in the range. The default is min.
- `smoothing`: the seconds that a change across the full range takes. With
  0 (the default), a change applies at the next update.

A named parameter has these keys:

- `values`: a list of 1 to 32 different names. Required. The game gets the
  number of a name with `rkau_param_find_value`.
- `default`: one of the names. The default is the first.

### `curves`

Each curve is a table `[[events.NAME.curves]]` that changes one value of the
sound with a number parameter:

- `param`: the name of a number parameter of the event.
- `target`: `volume_db` (from -96 to 24), `pitch_semitones` (from -24 to
  24), `low_pass_hz` or `high_pass_hz` (from 10 to 20000).
- `points`: 1 to 64 pairs `[x, y]`, with x in the range of the parameter and
  going up.

Between two points, the value moves in a straight line in dB, in semitones,
or in octaves for a frequency. Before the first point and after the last
one, it stays at the value of that point. The `volume_db` curves add
together, and so do the `pitch_semitones` curves. An event with a
`low_pass_hz` or `high_pass_hz` curve gets a 12 dB per octave filter on each
voice. The filter uses the lowest low-pass cutoff and the highest high-pass
cutoff of the curves. A change of a value moves over 5 ms,
so that it does not click.

### `sound_sets`

Other variants for each value of a named parameter. The table has the key
`param`, the name of the parameter, and a list of paths, in the form of
`sounds`, for each value that has its own variants. A play uses the set of
the value at the time of the play, or `sounds` for a value with no set.
Each set picks its variants on its own. The other keys of the event apply
to all sets. A change of the parameter does not change a sound that plays.

### `spatial`

A `spatial` table makes the event a 3D event
([adr/0013-3d-panning-attenuation-doppler-and-cones.md](adr/0013-3d-panning-attenuation-doppler-and-cones.md)).
It pans to the direction of its place (`rkau_instance_set_position`) from
the listener (`rkau_listener_set`). A 3D event plays the mono mix of a
stereo file. Its keys, all optional:

| Key | Value | Default |
| --- | --- | --- |
| `min_distance` | More than 0, less than `max_distance`. | 1 |
| `max_distance` | More than `min_distance`. | 100 |
| `attenuation` | `inverse`, `linear` or a list of points `[distance, dB]`. | `inverse` |
| `doppler` | The amount of Doppler pitch, from 0 (off) to 10. | 1 |
| `cone_inner_degrees` | A full angle from 0 to 360, at most the outer one. | 360 |
| `cone_outer_degrees` | A full angle from 0 to 360. | 360 |
| `cone_outer_volume_db` | The volume outside the outer angle, from -96 to 0. | 0 |

- `inverse`: the volume is min_distance / distance, at most 1, and stays at
  the value of `max_distance` after it.
- `linear`: from the full volume at `min_distance` to silence at
  `max_distance`.
- A list of 1 to 64 points `[distance, dB]`, with distances 0 or more and
  going up, and dB from -96 to 0. Between two points, the volume moves in a
  straight line in dB. With a list, `min_distance` and `max_distance` are an
  error.

The Doppler pitch uses `rkau_context_desc.speed_of_sound` and stays from -12
to 12 semitones. The cone uses the `forward` direction of the instance:
inside the inner angle the volume is full, outside the outer angle it is
`cone_outer_volume_db`, and between them it moves in a straight line in dB.
The distance and the cone count for `stop_quietest` and for the choice of
the voices.

## Music

<!-- example: tests/docs/data/events.toml#fight -->
```toml
[music.fight]
bpm = 120
beats_per_bar = 4
volume_db = -3
bus = "music"

# How large the danger is. A change of the full range takes 2 seconds.
[music.fight.params.danger]
range = [0, 1]
smoothing = 2

[music.fight.sections.calm]
bars = 2
layers = [
    { sound = "sounds/fight_strings.wav" },
]

[music.fight.sections.battle]
bars = 2

[[music.fight.sections.battle.layers]]
sound = "sounds/fight_strings.wav"

[[music.fight.sections.battle.layers]]
sound = "sounds/fight_bass.wav"
volume_db = -2

# The drums come in with the danger.
[[music.fight.sections.battle.layers]]
sound = "sounds/fight_drums.wav"
curves = [
    { param = "danger", target = "volume_db", points = [[0.2, -96], [0.4, -12], [1, 0]] },
]
```

A piece of music is a table in the table `music`: `[music.NAME]`. It has a
tempo and one or more sections, and each section has one or more layers. A
layer is one sound file. The game plays one section at a time, and all its
layers start on the same frame and stay together. A section repeats after
its number of bars, not at the end of its files
([adr/0027-interactive-music.md](adr/0027-interactive-music.md)).

A name of a piece can be in only one event file of a context. A piece and an
event can have the same name.

### The keys of a piece

| Key | Value | Default |
| --- | --- | --- |
| `bpm` | Beats per minute, from 20 to 400. | It must be there. |
| `beats_per_bar` | A whole number from 1 to 16. | 4 |
| `volume_db` | A number from -96 to 24. | 0 |
| `load` | `compressed`, `decoded` or `stream`. | `stream` |
| `bus` | The name of a bus of the mix file. | `master` |
| `params` | A table of number parameters, at most 8. | None. |
| `sections` | A table of sections, from 1 to 32. The first one is the start section. | It must be there. |

### The keys of a section

| Key | Value | Default |
| --- | --- | --- |
| `bars` | The length of the section: a whole number from 1 to 1024. | It must be there. |
| `layers` | A list of layers, from 1 to 8. | It must be there. |
| `bpm` | The tempo of this section. | The one of the piece. |
| `beats_per_bar` | The beats of one bar of this section. | The one of the piece. |
| `change_at` | When the music can go to this section: `bar`, `beat`, `end` or `now`. | `bar` |
| `fade_in` | Seconds, 0 or more, from the start of the section. | 0 |
| `fade_out` | Seconds, 0 or more, when the music leaves the section before its end. | 0.4 |
| `loop` | `false`: the section plays once. `true` is an error in a section with `next`. | `true` |
| `next` | The name of the section of the piece that follows this one, which then plays once. | None. |

A layer is a table with these keys:

- `sound`: the path of its sound file. Required.
- `volume_db`: a number from -96 to 24. The default is 0.
- `curves`: a list of at most 16 curves, which change its volume.

A section must take 0.25 seconds or more. Its length is `bars` x
`beats_per_bar` x 60 / `bpm` seconds, rounded down to a whole frame of its
sound files.

### Layers that follow the game

A piece can have game parameters, for example how large the danger is, and
the curves of a layer change its volume with them. So the drums come in when
the fight gets harder. The keys of `[music.NAME.params.PARAM]` are the ones of
a number parameter of an event ([`params`](#params)): `range`, `default` and
`smoothing`. A parameter of a piece cannot have `values`. A curve has the keys
of a [curve of an event](#curves), and its `target` can only be `volume_db`.

The game sets a parameter of a piece with `rkau_music_set_param`. All sections
of the piece use the same value. It stays when the music goes to another
section or stops.

A layer plays on when it is silent. So it stays on the beat, and it comes in at
the right place of the section. It also keeps its voice, and its stream or
decoder.

### Changes between sections

The game asks for another section with `rkau_music_play`, and `change_at` of
that new section tells when it starts:

- `bar`: at the next bar line of the section that plays.
- `beat`: at the next beat of the section that plays.
- `end`: when the section that plays gets to its end.
- `now`: at once.

The change is exact to the frame. The new section always starts at its first
bar. The old one fades out under it over its `fade_out`. When the change comes
at the end of the old section, it does not fade: the part of its files after
the last bar plays under the new section, for example a last echo.

When the files of the new section are not ready at that time, the old section
plays on, and the change comes at the next bar, beat or end, so there is no
gap. Only an old section with `loop = false` ends the music at its end, and
the new section starts as soon as its files are ready. A section of another
piece follows by the same rules. With no music, or
with music that fades out after `rkau_music_stop`, the section starts at once.

During a change, the streams of both sections are open. An event file whose
piece needs more streams than the context has (`rkau_context_desc.max_streams`)
gives a warning.

A section with `next` plays once, and the section `next` follows with no gap,
also when the `change_at` of that one is not `end`. When that one
cannot start yet, because its files are not ready or the pools have no room,
the section plays again. It repeats when no file of `next` can play. A section that the game asks for goes before
`next`. So an intro is a section of its own:

<!-- example: tests/docs/data/events.toml#town -->
```toml
[music.town]
bpm = 120
bus = "music"

# The intro plays once, and then the day repeats.
[music.town.sections.intro]
bars = 1
next = "day"
layers = [{ sound = "sounds/fight_strings.wav" }]

[music.town.sections.day]
bars = 2
change_at = "end"
fade_in = 0.5
layers = [{ sound = "sounds/fight_bass.wav" }]
```

A section with `loop = false` and no `next` plays once, and then the music
ends.

### The sound files of a section

- The first frame of each file is the first beat of the section.
- A file can be longer than the bars of its section, for example with a last
  echo. The repeats do not play the part after the bars: it plays when the
  music leaves the section at its end. For a stream, the library keeps the
  start of that part in memory, as for
  [a loop](c-api.md#streams). When the file is shorter, the rest of the
  section is silent, with a warning.
- All files of a section must have the same sample rate. The section plays
  without a file that has another one than the first file, with a warning.
- The loop points and the markers of a file have no effect in a section.

## Sound files

A sound file is one of these, with 1 or 2 channels and 1000 to 384000
frames per second:

- A WAV file with 16-bit or 24-bit PCM, 32-bit float, or 4-bit IMA ADPCM
  samples.
- An Ogg Vorbis file. Its comment header must fit in one Ogg page (about
  64 KB, so no large cover image). A build without the Ogg Vorbis decoder
  (the CMake option `RAKIT_AUDIO_VORBIS=OFF`) cannot decode it: its load
  gives the same warning as a file of no known format.
- An MP3 file: see [MP3 files](#mp3-files).
- A file of a decoder plug-in ([plug-ins](plugins.md)).

The library changes the sample rate of each sound to the rate of the
context while it plays.

### MP3 files

An MP3 file has Layer III audio of MPEG 1, 2 or 2.5, with a constant or a
variable bit rate, in mono, stereo or joint stereo. The library finds the format
from the content of the file, not from its name. It cannot play Layer I and
Layer II files, and files in free format (their frames do not tell the bit
rate). A build without the MP3 decoder (the CMake option `RAKIT_AUDIO_MP3=OFF`)
gives the same warning as for a file of no known format.

- **Prefer Ogg Vorbis for music that loops.** An MP3 encoder adds silence at the
  start and at the end of the sound. LAME and FFmpeg write the length of this
  silence into the file, and the library removes it: the sound then has exactly
  the frames of its source, and a loop has no gap. A file from another encoder
  can keep the silence, and then a loop has a gap. An Ogg Vorbis file never has
  this problem, and it can have its loop points itself.
- **Tags** (ID3v1, ID3v2, APE) can have any size, also with a large cover
  picture. They stay in memory with the file in the mode `compressed`, so remove
  a picture that the game does not need. A stream does not read a large tag: it
  goes on after it.
- **A damaged part** of a file is left out: the sound goes on with the next good
  MP3 frame, and the file is shorter. A frame with another sample rate or channel
  count than the first one is damage too. A file with no MP3 frame gives a
  warning.
- **The stack:** each decoder call uses about 17 KB of the stack of the audio
  thread. Most systems give an audio thread much more. A game that makes this
  thread itself must give it enough.

#### MP3 streams

With the load mode `stream`, the library does not know the place of each MP3
frame in the file. It depends on the bit rate and on the loop how it finds one:

| MP3 stream | Start position | Loop points, bars of music | First play |
| --- | --- | --- | --- |
| constant bit rate, with the header of LAME or FFmpeg | exact | exact | starts at once |
| constant bit rate, no header or a cut file, `loop = true` or a layer of music | exact | exact | [counts the MP3 frames first](#the-count-of-an-mp3-stream) |
| constant bit rate, no header or a cut file, no loop | exact | no loop | starts at once |
| variable bit rate, `loop = true` or a layer of music | exact | exact | [counts the MP3 frames first](#the-count-of-an-mp3-stream) |
| variable bit rate, no loop | **near the position** | no loop | starts at once |

- **A near start position** can be wrong by more than one second in a song of
  four minutes. The sound has no click there, and it plays to the end of the file.
  With the silence that the encoder added at the end, it can be up to 0.1 seconds
  longer. `rkau_instance_get_play_position` counts from the position that the game
  asked for. When the position must be exact, use a constant bit rate, Ogg
  Vorbis, or the load mode `compressed`.
- **When the first frames are much larger than the others** and the file has no
  header of LAME or FFmpeg, the calculated place can come after the end of the
  file. The library then reads the file from its start to find the position, so
  the play starts late. For the same reason, a start position after the end of a
  file with no header reads the whole file before the play ends.
- **Some MP3 files in one file** (joined, each with its header) play as one
  sound. Only the first header counts, so a start position in the other parts is
  near when their bit rate is about the same.
- **Files joined from parts with different bit rates** can look like one bit
  rate at their start. A loop is exact, because it counts. A start position with
  no loop can then be wrong.
- **Damage and a constant bit rate:** the places of a damaged file come from its
  bit rate, as if no MP3 frame was missing. So a start position and the loop
  points after the damage can differ from the same file in memory by the frames
  that are missing. When the damage is right before a place, the library sees it.
  It then counts the MP3 frames of a loop, and a start position is only near.
- A stream with no audio gives a warning when it plays, and not at the load. The
  audio of a file that does not start with a tag or an MP3 frame must start in the
  first blocks.

##### The count of an MP3 stream

The library counts the MP3 frames: it reads the file from its start to the end of
the loop, so the first play of the sound starts late. It is about half a second
for a loop of four minutes at 128 kbit/s, with 60 updates for each second and the
default size of the blocks. A slow disk makes it longer. The sound keeps the
places, so the next plays start at once. A change of the file or of the event file
starts a new count.

A loop of the whole file, with no loop points and no start position, needs no
count when the header of LAME or FFmpeg tells the length of the sound.

For music that must start on time, use a constant bit rate with the header of
LAME or FFmpeg, or Ogg Vorbis. Or play the event once with no volume before the
game needs it.

[adr/0028-minimp3-for-mp3.md](adr/0028-minimp3-for-mp3.md) and
[adr/0030-mp3-streams.md](adr/0030-mp3-streams.md) have the reasons.

### Markers

The cue points of a WAV file (its `cue ` chunk) are markers. The library
gives the game a notification when an instance reaches one
(`RKAU_NOTIFICATION_MARKER`), with the name from the `labl` chunk of the
LIST `adtl` chunk. A cue point with a length in an `ltxt` chunk is a
region, which also gives `RKAU_NOTIFICATION_MARKER_END` at its end. A game
can show subtitles with them
([adr/0011-wav-markers-and-marker-notifications.md](adr/0011-wav-markers-and-marker-notifications.md)).
The markers need a notification callback (`rkau_context_desc.notifications`).

## Errors and warnings

The diagnostics callback of the context
(`rkau_context_desc.diagnostics`) gets each error and warning with the
file, the line and the column.

- Errors: a TOML syntax error, and a known key with a wrong type or value.
  The load fails, gives `RKAU_ERROR_INVALID_FILE`, and changes nothing.
- Warnings: an unknown key, a missing or broken sound file, and a bad marker
  of a WAV file. The load goes on: an event loads without a variant that
  cannot play.

For a stream, the load only checks that the stream interface can open the
file. A stream file with no known audio, and one that the game cannot read any
more, ends its instance when it plays, with a warning that names the file.

## Changes while the game runs

After `rkau_file_changed` for a changed event file, the instances that play
get the new `volume_db`, `pitch_semitones`, `params`, `curves`, `bus`,
`priority`, `fade_out` and `spatial` values at once. The other keys apply
from the next play. A sound file that changed applies at the next play of
its events.

The music that plays changes too, and it stays on the beat:

- At once: the `volume_db` of the piece and of its layers, `params`, `curves`,
  `fade_out`, `loop` and `next`. A section that waits for its start gets all
  new values, also `change_at` and `fade_in`.
- When a section starts again: the files, new layers, `bpm`, `beats_per_bar`,
  `bars`, `load`, `bus` and `fade_in`. A pass of the same section is not a new
  start.

The library finds each layer of the old list in the new list by its sound file,
so the layers can get another order in the event file. A layer whose file is not
in the new list is the layer at the same place: it plays its old file on, with
the new volume and curves. When that place has another layer of the old list,
the layer is gone. A layer that is gone plays on with its old volume until the
music leaves the section, and does not follow the parameters any more. It is
back when a later list has a new layer with its file. A layer whose sound file
does not load does not count in these lists.

See [adr/0017-hot-reload.md](adr/0017-hot-reload.md) and the
[C API guide](c-api.md#hot-reload).
