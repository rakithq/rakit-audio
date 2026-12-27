# The sound test room

A tour of Rakit Audio in one window. The on-screen controls come from
[Rakit UI](https://github.com/rakithq/rakit-ui) 0.2.0: only this sample uses
Rakit UI, the library does not. The debug data of the audio context is on
the right.

![The sound test room](../../docs/images/sound-test-room.png)

## Build and run

The room needs SDL3 3.2 or later. CMake downloads Rakit UI 0.2.0 and what it
needs to build (HarfBuzz, FreeType, Wuffs and the Slang shader compiler).

```sh
cmake --preset samples          # also sets RAKIT_AUDIO_BUILD_ROOM
cmake --build --preset samples
build/samples/samples/room/room
```

The room reads its files next to its program file: `room.html`,
`room.css`, `events.toml`, `mix.toml`, `sounds/` and `fonts/`. Each build
copies them there, so a build puts back a file that you changed next to the
program.

## What the room shows

Click a control, or press its key. Tab and the arrow keys move the focus,
and Enter and Space press the focused control. Esc quits.

The page has three tabs, Sounds, Music and Files. The key T changes the tab, and
the keys of all tabs work on each of them.

### The Sounds tab

| Part of the tour | Control | Key | What to hear and see |
| --- | --- | --- | --- |
| Streamed music | Play music / Stop music | M | An Ogg Vorbis loop that plays from its file a block at a time (`load = "stream"`). It fades in and out, and goes on where it stopped (`rkau_event_play_at`). |
| Pause snapshot | Pause game | P | The `pause` snapshot makes the music quieter and muffled, and `rkau_bus_set_paused` pauses the `game` bus: the steps and the drone stop where they are and go on after the pause. The debug data shows them as virtual instances while the bus is paused. |
| Footsteps: surface | Stone, Grass | 1, 2 | The named parameter `surface` picks the sound set of the next step. |
| Footsteps: speed | Walk ... Run range | [ and ] | The number parameter `speed` changes the time between two steps, and curves make a fast step louder and higher. |
| Footsteps | Walk | W | Plays a step at each interval. Each step picks another file (`random_no_repeat`) with a little random volume and pitch. |
| 3D source | Move | O | A drone loop flies on a circle that comes near the listener and goes away again. It gets quieter with distance, its pitch rises as it comes nearer and falls as it goes away (Doppler), and it pans from side to side. The top view shows the listener (square) and the drone (dot), with forward up. |
| 3D source: speed | Speed range | , and . | A faster drone has a larger change of Doppler pitch. |
| 3D source: path | Path range | 9 and 0 | The radius of the circle, from 6 m to 30 m. |
| Player volume | Music, Game and UI ranges | | `rkau_bus_set_volume` with the square of the range position, so the steps sound even. It lowers the bus and all buses below it, and the snapshots, the ducking and a save of `mix.toml` leave it as it is. The dialog has a bus of its own, so the Game range does not change it. |
| Mono output | Mono | N | `rkau_context_set_mono` plays the same signal on both sides, for a player who hears with one ear. Move the drone (O) and turn it on: it stays in the middle, but it still gets quieter with distance. |
| Hall reverb | Hall | H | The `hall` snapshot fades in the `hall` bus, a reverb that the `game` and `dialog` buses send to. |
| Dialog and ducking | Play the line | L | Six voice lines in one IMA ADPCM WAV file. The `dialog` bus ducks the music by 12 dB while it plays. |
| Subtitles from markers | (bottom of the window) | | Each line is a region marker in the WAV file. The marker notifications show the name of the region as a subtitle, from the start of the region to its end. |
| Sounds of the controls | Each button, checkbox and range | | A sound when the pointer goes onto a button, when Tab or an arrow key moves the focus, when a button or a checkbox goes down, when a checkbox changes and when a range changes. The `ui` bus plays them, so they do not stop in the pause. The keys of this table have no sound. |
| Hot reload | Hot reload panel | | Save `events.toml`, `mix.toml`, `room.html` or `room.css` next to the program: the change applies at once. An event or mix file with an error, or an HTML file that cannot load, keeps the old data. The panel shows the problem with its file, line and column until that file loads again with no problem. Rakit UI applies a style sheet with mistakes and gives warnings for the parts that it cannot read. |
| Debug data | Debug data panel | | Ten times in a second: the render time and load, a peak and RMS meter for each bus, the live instances with their bus, state, priority, loudness and distance, the pools, the memory and the counters (`rakit_audio_debug.h`). |

### The Music tab

![The Music tab](../../docs/images/sound-test-room-music.png)

| Part of the tour | Control | Key | What to hear and see |
| --- | --- | --- | --- |
| Interactive music | Calm, Battle, Victory | C, B, V | The sections of one piece of music (`[music.fight]`). A change waits for the next bar line, and the page shows the section that comes next (`rkau_music_play`). The victory plays once, and the calm music follows it. |
| | Stop | S | The music fades out (`rkau_music_stop`). The music loop of the Sounds tab also stops the interactive music, and the other way round. |
| Intensity | Intensity range | - and = | A game parameter of the piece (`rkau_music_set_param`): the strings of the battle come in at 30%, and the fast notes at 70%. The debug data shows each layer as an instance with the name of the piece. A layer that you do not hear plays on, so it comes in on the beat. |
| Beat | (the lights) | | `rkau_music_get_beat` with the time of now: the light of the beat is full on the beat, and then goes down. |
| Card | Strike | X | The room judges the press with the time of its input event: at most 40 ms from the beat is perfect, and at most 80 ms is good. The strip shows the last four presses. The swish answers at once. The notes of a good press have `start_at = "quarter_beat"`, so they are always in time with the music. |
| Calibration | Start, Close | K | Finds how late the player hears the sound. Listen to the metronome and press on 8 beats, with the button, X, Space or Enter. The room adds the middle one of the 8 times to the output delay (`rkau_context_set_output_delay`), and then the lights and the card use it. It can find a delay of up to 0.4 seconds, half of the time between two beats. While it is open, the music, the game and the dialog wait, only its own controls work, and Esc closes only the calibration. |
| | Set to 0 | Z | Takes the correction away, while the calibration is open or not. The presses start again. |

Try it with wireless headphones: without the calibration, a press on the beat
that you hear is too late for the card.

A button of Rakit UI calls its function when it goes up, and a click can take
0.1 seconds. That is too late for a beat. So the card uses the press sound of
the button, which comes when it goes down: `room.css` names it `beat_press`,
and `room_play_ui_sound` plays no event for this name, but judges the press.

### The Files tab

![The Files tab](../../docs/images/sound-test-room-files.png)

Drop a WAV, Ogg Vorbis or MP3 file on the window, on each of the tabs: the room
plays it by its path, with no event file (`rkau_file_play`).

| Part of the tour | Control | Key | What to hear and see |
| --- | --- | --- | --- |
| File by path | Play file / Stop file | F | The file plays from its start on the `music` bus. Before the first drop, it is `sounds/calm_melody.ogg` of the room. The other music stops. |
| Position and length | (the bar) | | `rkau_instance_get_play_position` and `rkau_instance_get_length`. The text tells if the length is exact or an estimate, as for an MP3 stream with no header of its encoder. |
| Load mode | Stream, Compressed, Decoded | | How the next play has the file in memory. The debug data shows the memory. |
| Loop | Loop | R | The next play repeats the file, or the loop in it. |

A file that cannot play shows its problem below the debug data.

## Hot reload

For example, play the drone (O), then open `events.toml` next to the program,
set `volume_db = -12.0` in `[events.drone]` and save: the drone that plays
gets quieter at once. Or set `amount_db = 24.0` in the `[[ducking]]` rule of
`mix.toml`, save, and play the line (L). Or play the battle (B), and give
the layer of `battle_drums.ogg` a `volume_db = -96.0`: the drums stop at once.

## The sounds of the controls

![The sounds of the controls](../../docs/images/room-ui-sounds.gif)

*The labels at the bottom right are the sound events that play.*

Rakit UI plays no sound: it gives the name of a sound from the style sheet
to a function of the game. The room plays the sound event with the same
name:

```css
/* room.css */
.button { -rk-sound-press: "ui_press"; }
```

```toml
# events.toml
[events.ui_press]
sounds = ["sounds/ui_press.ogg"]
bus = "ui"
```

`room_play_ui_sound` in `room.c` is the link: it finds the event by its name
and plays it. `main.c` gives this function to Rakit UI in
`rkui_context_desc.sounds`. A name with no event shows a problem in the hot
reload panel. So you can change the sound of a control while the room runs:
save another name in `room.css`, or another file or volume in `events.toml`.

## Other ways to run it

```sh
room --auto
room --screenshot FILE [STEP]...
```

`--auto` runs a tour of all parts but hot reload on a timer for 20 seconds
with no window, then stops. It fails on an error or a warning in a file, a
file that it cannot read, a failed call, a dialog line that does not show
all of its subtitles, a control of the tour that does not play its sounds, a
volume range that does not set the player volume of its bus, a mono output
with two different sides, a wrong section of the music, a card on the beat that
is not perfect, a calibration that finds a wrong correction, a control under the
calibration that works, a key of the calibration that does not, or a file by path
with no exact length. The tests run it with the dummy audio driver of SDL3:
`SDL_AUDIO_DRIVER=dummy room --auto`.

`--screenshot` runs the steps with no window and saves the last frame to
FILE (PNG when FILE ends in `.png`). The steps are `key K` (a key of the
table, for example `key m`), `click X Y` (in CSS px), `wait SECONDS` (of real
time) and `file PATH` (a sound file, as a drop on the window). For example:

```sh
room --screenshot room.png key m key w key o key h wait 2.5 key l wait 1.5
```

## Files

- `main.c`: the window, the audio device, the files, the input and the frame
  loop. The desktop streams read the blocks of the music on a thread of their
  own.
- `room.c`, `room.h`: the game side, with no SDL: the actions of the
  controls, their sounds, the logic of each frame, the marker notifications
  and the values that the page shows.
- `music_tab.c`, `music_tab.h`: the Music tab: the sections, the intensity, the
  lights, the card and the calibration.
- `files_tab.c`, `files_tab.h`: the Files tab: a file by its path, with its
  position and its length.
- `music_tab_test.c`: a test of the Music tab with no audio device: it renders
  the sound and moves the clock itself, so each press is at an exact time.
- `problems_test.c`: a test of the problems that the hot reload panel shows.
- `ui_sounds_test.c`: a test of the link from the names of the UI sounds to
  the sound events.
- `room.html`, `room.css`: the page of Rakit UI.
- `events.toml`, `mix.toml`: the sound events and the mix.
- `sounds/`: the sounds. They are all CC0; `sounds/CREDITS.txt` names each
  source file, its author, its page and its licence. `make_sounds.py` makes
  them from the downloaded packs. `make_music.py` computes the interactive
  music, the metronome and the sounds of the card, with no recordings.
- The fonts are Noto Sans (SIL Open Font License 1.1), from the Rakit UI
  source.
