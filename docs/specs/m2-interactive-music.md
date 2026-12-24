# Spec: Rakit Audio milestone 2 — interactive music

Status: ready

## Problem Statement

Music in a game must follow the game. A fight gets harder, and the strings come in. The player wins, and the music goes to a short victory part and then back to a calm one. In a game where the music is part of the rules, a card that the player plays on the beat does more than one that comes late.

With milestone 1, a game can play a music file as a looped sound event. To make it interactive, the game code must do the rest itself: count time, start several files in the same frame, find the next bar, fade the old music out, and guess what the player hears now. A render call mixes some time before the player hears it, and the game thread runs at the speed of the frames of the game, so game code cannot do this exactly.

Audio middleware has this, but it is closed source and paid above a budget limit. Open mixer libraries leave it to the game.

## Solution

The event files get a second kind of thing next to the sound events: a piece of music, `[music.NAME]`. A piece has a tempo and sections, and a section has layers, one sound file each. The game tells the library which section it wants, and which value a game parameter has. The library starts all layers of a section in the same frame, repeats the section by its number of bars, changes to another section exactly on a bar or a beat, and moves the volume of the layers with curves.

The game can ask which beat the player hears at a time of its own clock, also for the time of a button press. A sound event can wait for the next beat, so that an accent sound is always in time.

The sound designer sets all music rules in the event file, and can change them while the game runs.

## User Stories

### Composer and sound designer

1. As a sound designer, I want to define a piece of music in an event file with its tempo, so that the music rules are data and not game code.
2. As a composer, I want to export one sound file for each layer of each section, so that I can use my normal music program.
3. As a composer, I want a section to end after its number of bars and not at the end of its file, so that a file can have a last echo after the last bar.
4. As a composer, I want all layers of a section to stay together to the exact frame, so that they sound as one recording.
5. As a sound designer, I want to choose for each section when the music can go to it (the next bar, the next beat, the end of the old section, or now), so that a change fits the music.
6. As a sound designer, I want a fade in and a fade out for each section, so that a change is hard or soft.
7. As a sound designer, I want a section that plays once and then goes to another one, so that I can make an intro or a victory part.
8. As a sound designer, I want curves from a game parameter to the volume of a layer, so that layers come in when the fight gets harder.
9. As a sound designer, I want a sound event to start on the next bar, beat, half beat or quarter beat, so that accent sounds are in time.
10. As a sound designer, I want the music to change when I save the event file, so that I can tune it while the game runs.
11. As a sound designer, I want an error with the file and the line for a wrong key, so that I find my mistake.
12. As a sound designer, I want the music to go to a bus, so that ducking, snapshots and the volume of the player work for it as for each other sound.

### Game programmer

13. As a game programmer, I want to start a piece of music and change its section with one function, so that the game code only says what happens in the game.
14. As a game programmer, I want to call that function again for the section that plays with no effect, so that my code can call it in each frame.
15. As a game programmer, I want to stop the music with a fade, so that a scene can end.
16. As a game programmer, I want to know the beat that the player hears at the time of a button press, so that I can compare the two.
17. As a game programmer, I want to set the delay of the output, so that the beat is correct with a TV or with Bluetooth headphones.
18. As a game programmer, I want music that never has a gap when a file is late, so that a slow disk does not break the scene.
19. As a game programmer, I want the music to keep its voices when there are too many sounds, so that no layer goes missing.

### Player

20. As a player, I want the music to change with the game with no click and no wrong beat, so that it sounds made for the moment.
21. As a player, I want to correct the delay of my own screen and headphones, so that a card on the beat counts.

## Implementation Decisions

- **Data**: a piece of music is a table `[music.NAME]` in an event file, next to `[events.NAME]`. The keys and their limits are in [ADR 0027](../adr/0027-interactive-music.md).
- **C API**: `rkau_music_find`, `rkau_music_find_section`, `rkau_music_play`, `rkau_music_stop`, `rkau_music_set_param`, `rkau_music_get_beat` and `rkau_context_set_output_delay`. The SDL3 adapter gets `rkau_sdl3_get_clock` and `rkau_sdl3_device_get_delay`. All of them are additions to the ABI.
- **One piece at a time**: a context plays one piece, so the functions need no handle. Music in the game world, such as a radio, is a looped sound event.
- **Reader**: a separate module reads the music tables into plain definitions. It gives each error with its line, and knows nothing of sounds or threads.
- **Store**: the event store keeps the pieces, the sections and the layers of each event file with the sounds that they use. A load or a reload of a file takes all of its events and its music, or changes nothing.
- **Player**: a module on the game thread knows the section that plays and the one that waits. It asks the instance pool for one instance for each layer.
- **Instances**: a layer is an instance with no event. It has its voice, its stream and its fades as each other instance. It gives no notification, does not count for an instance limit, and never becomes virtual.
- **Mixer**: the voices of a section wait in the mixer until all of them are there, and one command lets them all go in the same frame.
- **Length of a section**: `bars` x `beats_per_bar` x 60 / `bpm` seconds, rounded down to a whole frame of the sound files one time.
- **Order of the work**: play one section; change the section; layers with curves and hot reload; the beat clock; accent sounds; the sound test room. Each step works on its own and has its own tests.

## Testing Decisions

- A good test gives sound files and an event file to the public C API, renders into memory, and compares the frames of the output. It does not look at the inside of the player or of the mixer.
- The test sounds are made by the tests: each frame of a ramp has its own value, so a test knows which frame of which file plays. No test uses recorded music.
- Exact start: each section start and each accent sound is compared with the exact frame of the beat, also for tempos where a beat is not a whole number of frames.
- Long run: the layers and the beat stay together over one hour of game time.
- The three load modes and the sound formats play a section in the same way, also a file that is longer or shorter than its bars.
- Late stream blocks: a layer that misses blocks comes back at the place where the other layers are.
- The beat clock gets render calls that come early and late, a pause, a section change and an output delay.
- The reader of the music tables has its own tests, one for each key and each error, with the line and the column.
- The thread check, the memory check, the allocation check of the audio thread and the fuzz test of the event files also cover the music.

## Out of Scope

- A tempo that changes inside a section.
- Sections in a random order.
- A section that starts at the bar where the old section is.
- Rules for a pair of sections, such as a drum fill only from calm to battle.
- Two pieces of music at the same time.
- Pitch changes, filters for one layer, and markers in music files. The filters of the bus work.
- A visual music editor.

## Further Notes

- The file of a layer starts exactly on the first beat of its section. An encoder that adds silence at the start of a file, as MP3 does, makes the layer late. Ogg Vorbis and WAV add none.
- An intro is its own section with `next`.
- The library has no calibration screen. The documentation gives the recipe: the game plays a slow beat, the player presses a button on each beat, and the game adds the middle value of `seconds_from_beat` to the output delay.
