# Changelog

The changes in each release. The rules for the version numbers are in
docs/adr/0003-semantic-versioning.md.

## 0.4.0 (2026-12-24)

The music of a game can now follow the game. A sound designer writes a piece
of music in the event file, with a tempo, sections and layers, and the game
tells which section it wants:

```toml
[music.fight]
bpm = 120
params.danger = { range = [0, 1], smoothing = 2 }

[music.fight.sections.calm]
bars = 4
layers = [{ sound = "calm_pads.ogg" }]

[music.fight.sections.battle]
bars = 4
change_at = "bar"

[[music.fight.sections.battle.layers]]
sound = "battle_bass.ogg"

[[music.fight.sections.battle.layers]]
sound = "battle_drums.ogg"
curves = [{ param = "danger", target = "volume_db", points = [[0.2, -96], [1, 0]] }]
```

- **Sections:** the music goes to another section exactly on the next bar, on
  the next beat, at the end of the old section, or at once. All layers of a
  section start on the same frame.
- **Layers:** the volume of a layer follows a parameter of the game, for
  example how hard the fight is.
- **The beat:** `rkau_music_get_beat` tells which beat the player hears at the
  time of a button press. The game can set the delay of the output, for
  example of wireless headphones, and the guide has a test that finds it.
- **Accent sounds:** an event with the key `start_at` waits for the next bar,
  beat, half beat or quarter beat of the music.
- **Hot reload:** the music changes when you save the event file.

The guides are in
[docs/event-files.md](https://github.com/rakithq/rakit-audio/blob/v0.4.0/docs/event-files.md#music)
and [docs/c-api.md](https://github.com/rakithq/rakit-audio/blob/v0.4.0/docs/c-api.md#music).
The [sound test room](https://github.com/rakithq/rakit-audio/tree/v0.4.0/samples/room)
has a new Music tab, where you can hear and play all of this.

A game that does not use the new parts needs no change in its code. Before
1.0, a program works only with the minor version that it was compiled with, so
compile the game again with the new header. If you compile the source files
with your own build system, add the new files in `src/capi`, `src/core` and
`src/data`.

One small change is in all sounds. A value such as the volume can change
between the play and the first frame of a sound. The sound now starts with the
new value. Before, it moved there from the old value in its first 5 ms.

### Features

- **audio:** add interactive music to the sound test room ([#54](https://github.com/rakithq/rakit-audio/pull/54))
- **audio:** start a sound on the next bar or beat of the music ([#53](https://github.com/rakithq/rakit-audio/pull/53))
- **audio:** give the beat of the music that the player hears ([#52](https://github.com/rakithq/rakit-audio/pull/52))
- **audio:** let the layers of the music follow the game ([#51](https://github.com/rakithq/rakit-audio/pull/51))
- **audio:** change the section of the music on the bar or the beat ([#50](https://github.com/rakithq/rakit-audio/pull/50))
- **audio:** play a piece of music in sections of layers ([#49](https://github.com/rakithq/rakit-audio/pull/49))

## 0.3.0 (2026-12-22)

The mixer and the Ogg Vorbis decoder are faster. They now use the SIMD
instructions of the processor, which compute several samples at once: SSE2 or
AVX2 on x64, and NEON on ARM64. The library takes the fastest ones that the
processor has, so one build of a game runs on each processor of its family.

The full scene of the benchmark has 128 Ogg Vorbis sounds in 3D, each with a
filter, and 1,024 virtual sounds. The time for each block of 512 frames
(10.7 ms of sound), on one processor core:

| Computer | 0.2.1 | 0.3.0 |
| --- | --- | --- |
| Laptop, Intel Core Ultra 5 225U, GCC | 0.80 ms | 0.40 ms |
| Desktop PC, Intel Core i5-4670, MSVC | 1.82 ms | 0.99 ms |

The laptop is the reference machine for the target of 0.5 ms
([docs/benchmarks.md](https://github.com/rakithq/rakit-audio/blob/v0.3.0/docs/benchmarks.md)).
A slower computer, such as this desktop PC, can need more time.

The last bits of a sample can be different from 0.2.1, and between two
processors. The largest difference that we measured is 0.0000005, where full
volume is 1. For only the plain C++ loops, set the new build option
`RAKIT_AUDIO_SIMD` to `OFF`; they are slower.

The C API and the event files do not change, so the code of a game needs no
change. Before 1.0, a program works only with the minor version that it was
compiled with, so compile the game again with the new header. If you compile
the source files with your own build system, add the new files in `src/codec`
and `src/core`. For MSVC,
[config/rakit_audio_config_example.h](https://github.com/rakithq/rakit-audio/blob/v0.3.0/config/rakit_audio_config_example.h)
tells which two files need the option `/arch:AVX2`.

### Features

- **audio:** mix with SSE2, AVX2 and NEON instructions, with the build option `RAKIT_AUDIO_SIMD` ([#43](https://github.com/rakithq/rakit-audio/pull/43))

### Fixes

- **audio:** decode Vorbis with SIMD instructions ([#44](https://github.com/rakithq/rakit-audio/pull/44))

## 0.2.1 (2026-12-22)

The mixer of 0.2.0 was slower than the one of 0.1.0. Now it is faster than
both: in the benchmark, 64 voices of a WAV file take 36% less time than in
0.2.0. This helps sounds that are decoded at the load. Sounds that are decoded
while they play, such as Ogg Vorbis files with the default load mode and
streams, take the same time as before.

The rendered sound, the event files and the C API do not change. A program
that was compiled with 0.2.0 works with 0.2.1.

### Fixes

- **audio:** mix decoded sounds faster ([#39](https://github.com/rakithq/rakit-audio/pull/39))

## 0.2.0 (2026-12-22)

More control of sounds that play. A game can set a player volume for each
bus, stop a whole bus with a fade, pause one sound, start a sound in the
middle, repeat only a part of it, and end a loop with its ending. A mono
output helps players who hear with one ear.

The C API only gets additions, so the code of a game needs no change. Before
1.0, a program works only with the minor version that it was compiled with, so
compile the game again with the new header. Two changes can need work in a
game that has such files or plug-ins: see the breaking changes.

Each stream sound of an event with `loop = true` now uses more memory: 160 KB
with the default stream blocks, to keep the start of its ending ready
([ADR 0025](https://github.com/rakithq/rakit-audio/blob/v0.2.0/docs/adr/0025-loop-ending.md)).

### Breaking changes

- **audio:** an event with `loop = true` now repeats only the loop of its sound file, when the file has loop points (the "smpl" chunk of a WAV file, or the comments `LOOPSTART` with `LOOPLENGTH` or `LOOPEND` of an Ogg Vorbis file). Before, the whole file repeated. For the old result, set `loop_start = 0` in the event, or remove the loop points from the file ([#35](https://github.com/rakithq/rakit-audio/pull/35))
- **audio:** a decoder plug-in must now seek to any frame in a stream too, not only to frame 0, when an event has loop points or the game uses a start position. The library also calls `seek` and `decode` of a stream on the game thread, at the same time as the audio thread decodes other voices, so a plug-in must keep the state of a voice in the voice memory only ([#35](https://github.com/rakithq/rakit-audio/pull/35)) ([#36](https://github.com/rakithq/rakit-audio/pull/36))

### Features

- **audio:** end a loop and play its ending ([#36](https://github.com/rakithq/rakit-audio/pull/36))
- **audio:** start a sound at a position and loop a part of it ([#35](https://github.com/rakithq/rakit-audio/pull/35))
- **audio:** add a mono output for players who hear with one ear ([#34](https://github.com/rakithq/rakit-audio/pull/34))
- **audio:** add a player volume, a stop for a whole bus and a pause for one sound ([#33](https://github.com/rakithq/rakit-audio/pull/33))
- **samples:** play the UI sounds of the sound test room as sound events ([#32](https://github.com/rakithq/rakit-audio/pull/32))
- make the Ogg Vorbis decoder a build option (`RAKIT_AUDIO_VORBIS`) with a user config file ([#29](https://github.com/rakithq/rakit-audio/pull/29))

### Fixes

- **desktop:** report a changed file also when it goes back to its old state before the next poll ([#31](https://github.com/rakithq/rakit-audio/pull/31))
- **debug:** give 0 as `play_seconds` of `rkau_debug_voice` when the play positions are off, not the last value ([#35](https://github.com/rakithq/rakit-audio/pull/35))
- **samples:** show the focus as a ring and keep the on color in the room ([#28](https://github.com/rakithq/rakit-audio/pull/28))

## 0.1.0 (2026-12-20)

The first release, at the end of milestone 1. A game plays sound events from
TOML files through the C API, with a bus mix, effects, snapshots, 3D sound
and hot reload. The sound test room sample shows all parts. Before 1.0, each
minor version can break the C API and the ABI.

### Features

- **samples:** add the sound test room with Rakit UI controls ([#24](https://github.com/rakithq/rakit-audio/pull/24))
- **audio:** add debug data for voices, bus levels, render times and memory ([#23](https://github.com/rakithq/rakit-audio/pull/23))
- **audio:** add decoder and effect plug-in interfaces ([#22](https://github.com/rakithq/rakit-audio/pull/22))
- **audio:** reload changed event, mix and sound files while they play ([#19](https://github.com/rakithq/rakit-audio/pull/19))
- **audio:** keep sounds without a voice as virtual instances ([#18](https://github.com/rakithq/rakit-audio/pull/18))
- **audio:** add snapshots with fades and priority to the mix file ([#12](https://github.com/rakithq/rakit-audio/pull/12))
- **audio:** add reverb, sends between buses and ducking to the mix file ([#11](https://github.com/rakithq/rakit-audio/pull/11))
- **audio:** play 3D events with a listener, pans, distance, cones and Doppler ([#10](https://github.com/rakithq/rakit-audio/pull/10))
- **audio:** drive sounds with game parameters, curves and sound sets ([#9](https://github.com/rakithq/rakit-audio/pull/9))
- **audio:** decode IMA ADPCM WAV files and give WAV marker notifications ([#8](https://github.com/rakithq/rakit-audio/pull/8))
- **audio:** load mix files with a bus tree, bus filters, a master limiter and bus pause ([#7](https://github.com/rakithq/rakit-audio/pull/7))
- **audio:** play Ogg Vorbis in compressed, decoded and stream load modes ([#6](https://github.com/rakithq/rakit-audio/pull/6))
- **audio:** add variants, random volume and pitch, fades, loops, priorities, instance limits and ended notifications ([#5](https://github.com/rakithq/rakit-audio/pull/5))
- **audio:** add the SDL3 backend adapter, the desktop file interface and the tiny sample ([#4](https://github.com/rakithq/rakit-audio/pull/4))
- **audio:** play sound events from TOML event files ([#3](https://github.com/rakithq/rakit-audio/pull/3))
- **audio:** add the context, the offline render and the golden WAV compare ([#2](https://github.com/rakithq/rakit-audio/pull/2))
