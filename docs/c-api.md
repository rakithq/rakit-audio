# C API guide

This page shows each function of the C API, by topic. The headers tell each
function in full, with each result code:

- [include/rakit_audio.h](../include/rakit_audio.h): the library.
- [include/rakit_audio_debug.h](../include/rakit_audio_debug.h): the debug
  data.
- [include/rakit_audio_desktop.h](../include/rakit_audio_desktop.h): the
  optional desktop helpers.
- [include/rakit_audio_sdl3.h](../include/rakit_audio_sdl3.h): the optional
  SDL3 backend adapter.

The examples are parts of one program,
[tests/docs/guide.c](../tests/docs/guide.c): a game with a car that drives
past, footsteps, an alarm, music and a line of dialog. It has no audio
device: it renders 3 seconds of its sound into a WAV file. The tests build
and run it with the files of [tests/docs/data](../tests/docs/data), so the
code on this page works with this version. [Getting started](getting-started.md)
shows a program with an audio device.

## Rules of the API

The rules for all functions are in [c-api-rules.md](c-api-rules.md). The
most important ones for a game:

- Each function that can fail gives an `rkau_result`: `RKAU_OK` (0) or an
  error code. On failure, a function changes nothing, and its out
  arguments get 0 or null.
- A struct with a `struct_size` field can get new fields at its end in a
  later version. Set all fields to zero first, then set `struct_size` to
  `sizeof` the struct, and `version` to `RKAU_VERSION` where the struct has
  it. A field that stays zero gets its default.
- All strings have a length and no terminating zero. They are UTF-8.
- Ids (`rkau_event_id`, `rkau_param_id`, `rkau_bus_id`,
  `rkau_snapshot_id`, `rkau_music_id`, `rkau_music_section_id`) and handles
  (`rkau_instance`) are never 0. Find each id once, not in each frame.
- A context has two thread roles: the game thread calls the functions, and
  the audio thread calls only `rkau_context_render`. See [threads](threads.md).
- The library gets all memory from the allocator of the game, reads all
  files through the file interface of the game, and has no global state.

This program counts the failed calls with a small function, and finds the
names of the files with a macro:

<!-- example: tests/docs/guide.c#check -->
```c
/* The failed calls and the diagnostics. */
static int problems = 0;

static void check(rkau_result result, const char* call) {
    if (result != RKAU_OK) {
        fprintf(stderr, "%s failed with %d\n", call, (int)result);
        ++problems;
    }
}

/* Finds a name with a find function of the C API, and checks the result. */
#define FIND(function, context, name, out) check(function(context, name, strlen(name), out), name)
```

## Version

`rkau_get_version` gives the version of the compiled library, packed in the
form of `RKAU_VERSION`. Before 1.0, each minor version can break the API
([adr/0003-semantic-versioning.md](adr/0003-semantic-versioning.md)), so
compare the major and the minor version:

<!-- example: tests/docs/guide.c#version -->
```c
    if (RKAU_VERSION_GET_MAJOR(rkau_get_version()) != RKAU_VERSION_MAJOR ||
        RKAU_VERSION_GET_MINOR(rkau_get_version()) != RKAU_VERSION_MINOR) {
        fprintf(stderr, "the library is not the version of the header\n");
        return 1;
    }
```

## Build options

`rkau_get_build_options` gives the build options of the compiled library:
a set of `RKAU_BUILD_OPTION_*` bits. A build without the Ogg Vorbis decoder
(the CMake option `RAKIT_AUDIO_VORBIS=OFF`) has no `RKAU_BUILD_OPTION_VORBIS`
bit, and one without the MP3 decoder (`RAKIT_AUDIO_MP3=OFF`) has no
`RKAU_BUILD_OPTION_MP3` bit. A game that ships Ogg Vorbis files can check the bit at start:

```c
    if ((rkau_get_build_options() & RKAU_BUILD_OPTION_VORBIS) == 0) {
        fprintf(stderr, "the library cannot decode Ogg Vorbis files\n");
    }
```

The options never change the header or the ABI. The README tells all
options.

## Memory

The game gives an allocator in `rkau_context_desc.allocator`
(`rkau_allocator`): an `allocate` and a `deallocate` function. The library
calls them only on the game thread: the audio thread never allocates. Each
call has a tag (`rkau_memory_tag`) that tells what the memory is for, for
example `RKAU_MEMORY_TAG_SOUND` for decoded sounds.
[Getting started](getting-started.md#the-first-sound) has an allocator on
the C heap.

The pools of a context have a fixed size, which `rkau_context_desc` sets:
voices, instances, commands, streams, decoders and markers. The context
allocates them in `rkau_context_create`. A play needs no allocation.

## Files

The library reads all files through the file interface of the game
(`rkau_file_interface`): a `load` function that gives all bytes of a file,
and a `release` function. A game with a package system gives its own
functions. The desktop helpers have a file interface on the file system:

- `rkau_desktop_files_create` makes one, with a root folder for relative
  paths.
- `rkau_desktop_files_get_interface` gives its functions for
  `rkau_context_desc.files`.
- `rkau_desktop_files_destroy` destroys it, after the contexts that use it.

<!-- example: tests/docs/guide.c#files -->
```c
    rkau_desktop_files* files = NULL;
    rkau_desktop_watch* watch = NULL;
    check(rkau_desktop_files_create(folder, strlen(folder), &files), "rkau_desktop_files_create");
    check(rkau_desktop_watch_create(files, &watch), "rkau_desktop_watch_create");
```

The watch (`rkau_desktop_watch_create`) is a file interface around the
desktop files that also finds changed files for hot reload; see
[hot reload](#hot-reload). [Voice-over in more languages](voice-over-languages.md)
shows an own file interface around another one.

## Diagnostics

The diagnostics callback (`rkau_context_desc.diagnostics`) gets each warning
and error of a file (`rkau_diagnostic`), with the file, line and column. Give
the text to the sound designer, for example in a console of the game.

<!-- example: tests/docs/guide.c#diagnostics -->
```c
static void on_diagnostic(void* user_data, const rkau_diagnostic* diagnostic) {
    (void)user_data;
    const char* severity = diagnostic->severity == RKAU_SEVERITY_ERROR ? "error" : "warning";
    fprintf(stderr, "%.*s:%u:%u: %s: %.*s\n", (int)diagnostic->file_length, diagnostic->file,
            diagnostic->line, diagnostic->column, severity, (int)diagnostic->message_length,
            diagnostic->message);
    ++problems;
}
```

## Make a context

`rkau_context_create` makes a context from an `rkau_context_desc`. The
fields that a game sets most:

| Field | What it is | Default |
| --- | --- | --- |
| `sample_rate` | The frames per second of the output, from 8000 to 192000. | Required. |
| `channel_count` | 2 (stereo), 6 (5.1) or 8 (7.1), in the order of WAV files and SDL3. | Required. |
| `allocator` | The memory functions. | Required. |
| `files` | The file interface. | No files. |
| `diagnostics` | The callback for warnings and errors in files. | None. |
| `notifications` | The callback for notifications. | None. |
| `streams` | The [stream interface](#streams) for the load mode `stream`. | None. |
| `max_voices` | The most sounds that play at one time. | 64 |
| `max_instances` | The most instances, with a voice or virtual. | 256 |
| `random_seed` | The seed of the random values. | A fixed seed. |
| `speed_of_sound` | For the Doppler pitch, in game units per second. | 343 |
| `clock` | The clock of the input events, for [the beat of the music](#the-beat). | No beat. |

The other fields set the sizes of the command queue, the streams, the Ogg
Vorbis and MP3 decoders and the marker queue; the header tells each one.

<!-- example: tests/docs/guide.c#create -->
```c
    int ended = 0;
    stdio_streams streams = {folder};
    rkau_context_desc desc;
    memset(&desc, 0, sizeof(desc));
    desc.struct_size = sizeof(desc);
    desc.version = RKAU_VERSION;
    desc.sample_rate = 48000;
    desc.channel_count = 2;
    desc.allocator.allocate = heap_allocate;
    desc.allocator.deallocate = heap_deallocate;
    rkau_desktop_watch_get_interface(watch, &desc.files);
    desc.diagnostics.report = on_diagnostic;
    desc.notifications.user_data = &ended;
    desc.notifications.notify = on_notification;
    desc.streams.user_data = &streams;
    desc.streams.open = stream_open;
    desc.streams.read = stream_read;
    desc.streams.close = stream_close;
    desc.max_voices = 32;
    desc.random_seed = 7;
    check(rkau_desktop_clock_get(&desc.clock), "rkau_desktop_clock_get");

    rkau_context* context = NULL;
    check(rkau_context_create(&desc, &context), "rkau_context_create");
```

`rkau_context_destroy` destroys a context, after the audio thread stopped
its calls of `rkau_context_render` and the stream reads are complete:

<!-- example: tests/docs/guide.c#destroy -->
```c
    check(rkau_context_destroy(context), "rkau_context_destroy");
    rkau_desktop_watch_destroy(watch);
    rkau_desktop_files_destroy(files);
```

## Load the files and find the names

`rkau_mix_load` loads the mix file ([mix files](mix-files.md)), and
`rkau_event_file_load` an event file ([event files](event-files.md)). Load
the mix first. Then find each name once:

- `rkau_event_find`: a sound event.
- `rkau_music_find`: a piece of music, and `rkau_music_find_section`: one of
  its sections.
- `rkau_param_find`: a game parameter, and `rkau_param_find_value`: the
  number of a value name of a named parameter.
- `rkau_bus_find`: a bus. The master bus has an id also with no mix.
- `rkau_snapshot_find`: a snapshot of the mix.

<!-- example: tests/docs/guide.c#load -->
```c
    check(rkau_mix_load(context, "mix.toml", 8), "rkau_mix_load");
    check(rkau_event_file_load(context, "events.toml", 11), "rkau_event_file_load");

    rkau_event_id footstep = 0;
    rkau_event_id engine = 0;
    rkau_event_id alarm = 0;
    rkau_event_id music = 0;
    rkau_event_id line = 0;
    FIND(rkau_event_find, context, "footstep", &footstep);
    FIND(rkau_event_find, context, "engine", &engine);
    FIND(rkau_event_find, context, "alarm", &alarm);
    FIND(rkau_event_find, context, "music", &music);
    FIND(rkau_event_find, context, "line", &line);
    rkau_music_id fight = 0;
    rkau_music_section_id battle = 0;
    FIND(rkau_music_find, context, "fight", &fight);
    check(rkau_music_find_section(context, fight, "battle", 6, &battle), "battle");
    rkau_param_id surface = 0;
    rkau_param_id speed = 0;
    rkau_param_id rpm = 0;
    rkau_param_id danger = 0;
    uint32_t grass = 0;
    FIND(rkau_param_find, context, "surface", &surface);
    FIND(rkau_param_find, context, "speed", &speed);
    FIND(rkau_param_find, context, "rpm", &rpm);
    FIND(rkau_param_find, context, "danger", &danger);
    check(rkau_param_find_value(context, surface, "grass", 5, &grass), "grass");
    rkau_bus_id master = 0;
    rkau_bus_id game = 0;
    rkau_snapshot_id pause = 0;
    FIND(rkau_bus_find, context, "master", &master);
    FIND(rkau_bus_find, context, "game", &game);
    FIND(rkau_snapshot_find, context, "pause", &pause);
```

A load with an error gives `RKAU_ERROR_INVALID_FILE` and changes nothing; the
diagnostics callback tells where the error is.

## Play sounds

`rkau_event_play` plays a new instance of an event, and gives its handle.
The sound starts at the next `rkau_context_update`, or at the next bar or beat
of the music when the event has the key
[`start_at`](event-files.md#start_at). Give null for the handle when the game
does not need it.

`rkau_event_set_param` sets the start value of a game parameter for the next
plays of an event, and `rkau_instance_set_param` sets the value of one
instance. A number value moves to the new value with the `smoothing` of the
parameter. A named value is a number from `rkau_param_find_value`.

For 3D events, `rkau_listener_set` sets the place and the directions of the
listener (`rkau_listener`), and `rkau_instance_set_position` sets the place,
the movement and the direction of an instance (`rkau_instance_position`).
The space is right-handed: with forward -Z and up +Y, right is +X. Before an
instance starts, its place applies at once, so the sound starts there.

<!-- example: tests/docs/guide.c#play -->
```c
    /* The listener at the place of the camera, with no movement. */
    rkau_listener listener;
    memset(&listener, 0, sizeof(listener));
    listener.struct_size = sizeof(listener);
    listener.forward.z = -1.0f;
    listener.up.y = 1.0f;
    check(rkau_listener_set(context, &listener), "rkau_listener_set");

    /* Music and a line of dialog, which ducks the music. */
    rkau_instance music_sound = 0;
    check(rkau_event_play(context, music, &music_sound), "music");
    check(rkau_event_play(context, line, NULL), "line");

    /* An alarm 10 m in front of the listener, which points at it. */
    rkau_instance alarm_sound = 0;
    rkau_instance_position place;
    memset(&place, 0, sizeof(place));
    place.struct_size = sizeof(place);
    place.position.z = -10.0f;
    place.forward.z = 1.0f;
    check(rkau_event_play(context, alarm, &alarm_sound), "alarm");
    check(rkau_instance_set_position(context, alarm_sound, &place), "alarm place");

    /* Footsteps on grass: the start value of the parameter for the next
     * plays of the event. */
    check(rkau_event_set_param(context, footstep, surface, (float)grass), "surface");

    /* A car that drives past. */
    rkau_instance car = 0;
    check(rkau_event_play(context, engine, &car), "engine");
```

`rkau_instance_stop` stops an instance with a fade: a time in seconds, 0 for
at once, or `RKAU_FADE_EVENT` for the `fade_out` of the event.
`rkau_instance_get_state` gives the state of an instance, as the game thread
knows it:

| State | What it means |
| --- | --- |
| `RKAU_INSTANCE_STATE_PLAYING` | It plays with a voice, or starts at the next update or at a beat of the music ([`start_at`](event-files.md#start_at)). |
| `RKAU_INSTANCE_STATE_VIRTUAL` | It plays with no voice: it makes no sound, but its play position moves on. In a pause of the instance or its bus, the position waits. |
| `RKAU_INSTANCE_STATE_STOPPING` | It fades out after a stop. |
| `RKAU_INSTANCE_STATE_ENDED` | It ended. Its handle is stale: other functions give `RKAU_ERROR_STALE_HANDLE` for it. |

<!-- example: tests/docs/guide.c#state -->
```c
    rkau_instance_state state = RKAU_INSTANCE_STATE_ENDED;
    check(rkau_instance_get_state(context, car, &state), "rkau_instance_get_state");
    printf("the car is %s\n", state == RKAU_INSTANCE_STATE_STOPPING ? "stopping" : "not stopping");
    printf("%d instances ended\n", ended);
```

`rkau_event_play_at` starts a sound in the middle, and
`rkau_instance_get_play_position` tells where a sound is. Both use seconds of
the sound file as a `double`. So music can go on where it stopped, also after
the load of a saved game:

<!-- example: tests/docs/guide.c#position -->
```c
    /* A fight stops the music, which goes on from the same place after it. */
    double music_position = 0.0;
    check(rkau_instance_get_play_position(context, music_sound, &music_position), "position");
    check(rkau_instance_stop(context, music_sound, 1.0f), "stop music");
```

<!-- example: tests/docs/guide.c#position-back -->
```c
    /* After the fight: */
    check(rkau_event_play_at(context, music, music_position, &music_sound), "music again");
```

Read the position before the stop: an instance that ended has none. For an
exact frame of a file, give `frame / sample_rate` as a `double`, for example
`529200 / 44100.0`. A saved game must keep the full `double`: as text, it needs
17 significant digits. The loop of an event can repeat only a part of its sound
([loop points](event-files.md#loop_start-and-loop_end)). A position after such
a loop plays the rest of the sound once. When the loop goes to the end of the
sound, a position after it goes on at the correct place inside the loop. A
sound with no loop ends at once.

`rkau_instance_end_loop` lets a sound leave its loop: it plays the part after
the loop once, and then it ends with its "ended" notification. The event tells
whether the loop ends at the end of its pass or at once
([`loop_exit`](event-files.md#loop_exit-and-loop_exit_fade)):

<!-- example: tests/docs/guide.c#end-loop -->
```c
    /* The level is done: the music plays its last bars, and ends. */
    check(rkau_instance_end_loop(context, music_sound), "end loop");
```

The sound still plays until its ending is over: a stop fades it out, and it
counts for the `max_instances` of its event. A paused sound leaves its loop
after the resume. The call does nothing for a sound with no loop.

## Play a file by its path

A game does not know each file when the sound designer writes the event files:
the player can have music files of their own, or a list of recordings.
`rkau_file_play` plays a file by its path, with no event file. Fill
`rkau_file_play_desc`: when all of it is zero but `struct_size` and the path, the
file is a stream on the master bus, at full volume, from its start and once.

<!-- example: tests/docs/streamed_music.c#play-file -->
```c
    /* A file that the player chose: a stream on the master bus. */
    const char* path = "sounds/music.wav";
    rkau_file_play_desc play;
    memset(&play, 0, sizeof(play));
    play.struct_size = sizeof(play);
    play.path = path;
    play.path_length = strlen(path);
    play.volume_db = -3.0f;
    play.fade_in_seconds = 0.5f;
    rkau_instance song = 0;
    check(rkau_file_play(context, &play, &song), "rkau_file_play");
```

| Field | What it does |
| --- | --- |
| `path`, `path_length` | The path, as the stream interface or the file interface of the game gets it. |
| `load_mode` | `RKAU_LOAD_MODE_STREAM`, `RKAU_LOAD_MODE_COMPRESSED` or `RKAU_LOAD_MODE_DECODED`: see the key [`load`](event-files.md#load). |
| `bus` | An id from `rkau_bus_find`, or 0 for the master bus. |
| `volume_db` | The volume in decibels, from -96 to 24. |
| `loop` | 1 to repeat the sound: its loop is the one in a WAV or an Ogg Vorbis file, or else the whole file. |
| `start_seconds` | The start position in seconds of the file. |
| `fade_in_seconds` | The time of the fade in. |

- The result is an instance: stop it, pause it, end its loop, and read its state
  and its position as for an event. It gives the "ended" notification too, with
  the event 0. It has the priority 128 and no instance limit. It has no
  `fade_out`, so give `rkau_instance_stop` a time.
- The files can be WAV, Ogg Vorbis and MP3 files, and files of a decoder plug-in
  ([sound files](event-files.md#sound-files)).
- The call reads a file in memory on the game thread. For a long file, use a
  stream, or call it while a loading screen shows.
- Plays of one path at the same time share the file. After the last one ended,
  the next `rkau_context_update` releases it. So a sound that plays often is
  better in an event file, which keeps it in memory.
- `RKAU_ERROR_FILE_READ` tells that the game cannot open the file, and
  `RKAU_ERROR_INVALID_FILE` that a file in memory has no known audio. A stream
  finds this out after its first read: its instance then ends, and the
  diagnostics callback gets a warning with the path.
- With no stream interface, a stream plays with the load mode `compressed`, and
  the diagnostics callback gets a warning.

`rkau_instance_get_length` gives the length of the file of an instance in
seconds, also for an event. A pitch change and a loop do not change it, and the
silence that an MP3 encoder adds does not count. Its kind tells how good it is:

| Kind | When |
| --- | --- |
| `RKAU_LENGTH_EXACT` | A sound in memory. A stream of a WAV or an Ogg Vorbis file, of an MP3 file with the header of LAME or FFmpeg, or of a decoder plug-in that gives a frame count. |
| `RKAU_LENGTH_ESTIMATE` | A long MP3 stream with no such header, or one that was cut, calculated from the size of the file and the bit rate of its first frames. An Ogg Vorbis stream that lost its end. |
| `RKAU_LENGTH_UNKNOWN` | A stream before its first blocks are there, and a file that does not tell its length. |

<!-- example: tests/docs/streamed_music.c#length -->
```c
/* Shows the time of a sound that plays, for example "12.5 of 180.0 s". */
static void print_time(rkau_context* context, rkau_instance instance) {
    double position = 0.0;
    double length = 0.0;
    rkau_length_kind kind = RKAU_LENGTH_UNKNOWN;
    check(rkau_instance_get_play_position(context, instance, &position), "position");
    check(rkau_instance_get_length(context, instance, &length, &kind), "length");
    if (kind == RKAU_LENGTH_UNKNOWN) {
        printf("%.1f s\n", position);
    } else {
        const char* about = kind == RKAU_LENGTH_ESTIMATE ? "about " : "";
        printf("%.1f of %s%.1f s\n", position, about, length);
    }
}
```

## Music

A [piece of music](event-files.md#music) has sections, for example "calm" and
"battle", and each section has layers that play together
([adr/0027-interactive-music.md](adr/0027-interactive-music.md)).
`rkau_music_play` plays one section, `rkau_music_set_param` sets a value that
its layers follow, and `rkau_music_stop` fades the music out:

<!-- example: tests/docs/guide.c#music -->
```c
    /* The fight has its own music, which starts with its section "calm". */
    check(rkau_music_play(context, fight, 0), "fight music");
    check(rkau_context_update(context, 1.0f / 60.0f), "rkau_context_update");
    /* The first enemy attacks. The music changes at the next bar line: */
    check(rkau_music_play(context, fight, battle), "battle music");
    check(rkau_context_update(context, 1.0f / 60.0f), "rkau_context_update");
    /* The fight gets harder, and the drums come in: */
    check(rkau_music_set_param(context, fight, danger, 0.8f), "danger");
    check(rkau_context_update(context, 1.0f / 60.0f), "rkau_context_update");
    /* The fight is over: */
    check(rkau_music_stop(context, 2.0f), "stop fight music");
```

A context plays one section at a time, which repeats after its number of bars.
The first section starts as soon as its files are ready. Each other one starts
on the exact frame that its key
[`change_at`](event-files.md#changes-between-sections) tells, for example the
next bar line, and the old section fades out under it. All layers of a section
start on the same frame. The game thread does not need to be in time: the
mixer finds the bar line itself. When the files are not ready at the bar line,
the old section plays on up to the next one. Only a section with `loop = false`
does not: the music is then silent after its end, up to the start of the new
section.

The last call wins, so the game can call `rkau_music_play` in each frame with
the section that it wants now. A call for the section that plays takes back a
change that did not come yet, and does nothing else. Ask only one time for a
section that plays once (`loop = false` or `next`), such as a victory section:
after its end, a call starts it again.

`rkau_music_set_param` sets a game parameter of a piece
([layers that follow the game](event-files.md#layers-that-follow-the-game)).
The value belongs to the piece and not to a play: it stays when the music goes
to another section, stops or starts again. While the player hears the piece,
the value moves over its `smoothing` time, and else it is there at once. So a
game can set the danger before the fight starts, and in each frame after it.

The layers use instances, voices, streams and decoders of the pools of the
context. They always keep their voices, and `rkau_music_play` gives
`RKAU_ERROR_POOL_FULL` when the pools do not have room for all layers: the
music that plays goes on, and a section that waited does not start. When music
that fades out takes the room, the call gives `RKAU_OK`, and the section waits
for it. A sound that starts in that time can take the room first, and then the
section waits for that sound too. During a change, the old and the new section
both use the pools: two sections with 8 stream layers each need all 16 streams
of the default settings. A piece that needs more streams than the context has
gives a warning when its event file loads.

The music gives no notifications. A pause of its bus and `rkau_bus_stop_all`
work for it as for all sounds.

### The beat

`rkau_music_get_beat` tells where the music is that the player hears at a time:
the section, the bar, the beat, and the time from the nearest beat. A game can
give more points for a button press on the beat, or let a light pulse with the
music.

The game gives the context a clock (`rkau_context_desc.clock`), and then asks
with times of the same clock. Take the clock that gives the times of the input
events: for SDL3, it is the one from `rkau_sdl3_get_clock`. Give the time of the
event (`event.gbutton.timestamp`), and not the time at which the game reads it,
which is some milliseconds later:

<!-- example: tests/docs/guide.c#beat -->
```c
/* True when the player pressed a button on the beat: at most 80 ms before or
 * after it. `press_time` is the time of the input event. */
static bool is_on_beat(const rkau_context* context, uint64_t press_time) {
    rkau_music_beat beat;
    memset(&beat, 0, sizeof(beat));
    beat.struct_size = sizeof(beat);
    check(rkau_music_get_beat(context, press_time, &beat), "rkau_music_get_beat");
    return beat.is_playing != 0 && fabs(beat.seconds_from_beat) <= 0.08;
}
```

For a picture that moves with the music, give the time of now and use
`beat_fraction`, which goes from 0 to 1 in each beat. `next_section` tells which
section comes next, so a game can show a change before the player hears it. In a
pause of its bus the music waits, and the beat too: `is_playing` is 0, and the
other fields keep the place. With no clock, only this function gives an error.

The audio device asks for its frames a little early or late. The library takes
the average of these times, so the beat moves smoothly. When calls of
`rkau_context_render` for 10 ms or more come up to 10 ms early or late, spread
evenly, the beat is less than 3 ms wrong, from about two seconds after the first
call on. With smaller calls, one late call makes the ones after it late too. So
the average is later, by up to 7 ms for calls of 64 frames. This is an even
delay, and the test of the player below finds it.

After a break of the device, all sound comes later. The library starts a new
average after two calls when the break is longer than 50 ms, and after 16 calls or
more when it is shorter. The frames from before the last three breaks keep their
beat.

The music has no beat before it starts: a press a little before its first beat
has `is_playing` 0.

### The delay of the output

The player hears a frame some time after `rkau_context_render` made it: the
device has a buffer, and a TV or wireless headphones add more. The beat is
only right when the context knows this time. `rkau_context_set_output_delay`
sets it, from 0 to 1 second. It is the sum of two parts:

- The delay of the device. `rkau_sdl3_device_get_delay` gives an estimate.
- The correction of the player, for all that the game cannot know. A game where
  the beat counts needs a small test in its settings.

The steps of such a test:

1. Play a piece of music with a slow and clear beat, for example a click at 75
   beats per minute. With a faster beat, a long delay can look like the next
   beat: the test can find a delay of up to half a beat, which is 0.4 seconds
   here.
2. Set the delay of the device, or the one from the last test.
3. Ask the player to listen, to not look at the screen, and to press a button on
   each beat, 8 times or more. More presses give a better value.
4. For each press, keep the `seconds_from_beat` of its time.
5. Add the middle one of these values to the delay. The middle value is better
   than the average, because one missed beat does not change it.
6. Save the difference between the result and the delay of the device in the
   settings of the game. The library does not save it.

<!-- example: tests/docs/guide.c#calibration -->
```c
static int compare_seconds(const void* first, const void* second) {
    const double a = *(const double*)first;
    const double b = *(const double*)second;
    return (a > b) - (a < b);
}

/* Gives the output delay after the test: `delay` is the one during the test,
 * and `presses` has the seconds_from_beat of each press. */
static float corrected_delay(float delay, double* presses, size_t count) {
    qsort(presses, count, sizeof(presses[0]), compare_seconds);
    const float corrected = delay + (float)presses[count / 2];
    return fminf(fmaxf(corrected, 0.0f), RKAU_MAX_OUTPUT_DELAY);
}
```

The correction also has the delay of the button itself, for example of a
wireless controller, so the same value is right for the presses in the game. It
is a little wrong for a light on the screen, which has no button.

The Music tab of the [sound test room](../samples/room/README.md#the-music-tab)
has such a test, with lights and a card that use the result.

## Notifications

The notification callback (`rkau_context_desc.notifications`) gets an
`rkau_notification` on the game thread, in `rkau_context_update`:

- `RKAU_NOTIFICATION_ENDED`: an instance ended. Each instance gives it once.
  A music player starts the next file here.
- `RKAU_NOTIFICATION_MARKER`: an instance reached a marker of its WAV file,
  or the start of a region. The fields give its id, name, place and length.
- `RKAU_NOTIFICATION_MARKER_END`: an instance reached the end of a region, or
  the jump of a loop left the region.

All markers of an instance come before its "ended" notification. The
callback can play and stop sounds.

<!-- example: tests/docs/guide.c#notifications -->
```c
static void on_notification(void* user_data, const rkau_notification* notification) {
    int* ended = user_data;
    /* A newer header can have more fields than the library: read only the
     * fields that struct_size covers. */
    const size_t marker_fields =
        offsetof(rkau_notification, marker_name_length) + sizeof(notification->marker_name_length);
    if (notification->type == RKAU_NOTIFICATION_ENDED) {
        ++*ended;
    } else if (notification->type == RKAU_NOTIFICATION_MARKER &&
               notification->struct_size >= marker_fields) {
        printf("subtitle: %.*s\n", (int)notification->marker_name_length,
               notification->marker_name);
    }
}
```

## The game loop

The game calls `rkau_context_update` once in each frame, on the game thread,
with the game time since the last update. It sends the plays and stops to
the audio thread, gives the notifications, chooses the instances that get
the voices, and moves the fades of the ducking and the snapshots.

The audio thread calls `rkau_context_render` for the next frames of the
output: interleaved float samples. It never waits and never allocates. An
audio device calls it from its callback (the SDL3 adapter does). This
program calls it after each update, and writes the frames into a WAV file
with the WAV writer of the desktop helpers:

- `rkau_desktop_wav_writer_create` makes a 32-bit float WAV file.
- `rkau_desktop_wav_writer_write` adds frames.
- `rkau_desktop_wav_writer_close` writes the sizes and closes the file.

<!-- example: tests/docs/guide.c#loop -->
```c
    rkau_desktop_wav_writer* writer = NULL;
    check(rkau_desktop_wav_writer_create(output, strlen(output), 48000, 2, &writer),
          "rkau_desktop_wav_writer_create");
    float frames[2 * 800];
    for (int frame = 0; frame < 180 && writer != NULL; ++frame) {
        const float seconds = (float)frame / 60.0f;

        /* Hot reload: tell the context which files changed on the disk. */
        const char* path = NULL;
        size_t length = 0;
        while (rkau_desktop_watch_poll(watch, &path, &length) == RKAU_OK && path != NULL) {
            check(rkau_file_changed(context, path, length), "rkau_file_changed");
        }

        /* The game logic of this frame. */
        place.position.x = -20.0f + (13.0f * seconds);
        place.position.z = -5.0f;
        place.velocity.x = 13.0f;
        place.forward.z = 0.0f;
        check(rkau_instance_set_position(context, car, &place), "car place");
        check(rkau_instance_set_param(context, car, rpm, 1000.0f + (1500.0f * seconds)), "rpm");
        if (frame % 24 == 0) {
            rkau_instance step = 0;
            check(rkau_event_play(context, footstep, &step), "footstep");
            check(rkau_instance_set_param(context, step, speed, 4.0f), "speed");
        }
        if (frame == 60) {
            /* The pause menu opens: the game sounds wait, and the music
             * gets quiet and dull. */
            check(rkau_snapshot_set_active(context, pause, 1), "pause on");
            check(rkau_bus_set_paused(context, game, 1), "pause game");
        } else if (frame == 90) {
            check(rkau_snapshot_set_active(context, pause, 0), "pause off");
            check(rkau_bus_set_paused(context, game, 0), "resume game");
        } else if (frame == 110) {
            /* Only the alarm waits. */
            check(rkau_instance_set_paused(context, alarm_sound, 1), "pause alarm");
        } else if (frame == 140) {
            check(rkau_instance_set_paused(context, alarm_sound, 0), "resume alarm");
        } else if (frame == 165) {
            check(rkau_instance_stop(context, car, RKAU_FADE_EVENT), "stop car");
            check(rkau_instance_stop(context, alarm_sound, 0.1f), "stop alarm");
        }

        check(rkau_context_update(context, 1.0f / 60.0f), "rkau_context_update");

        /* The audio thread. Here the same thread renders the sound of the
         * frame into the file. */
        check(rkau_context_render(context, frames, 800), "rkau_context_render");
        check(rkau_desktop_wav_writer_write(writer, frames, 800), "rkau_desktop_wav_writer_write");
    }
    check(rkau_desktop_wav_writer_close(writer), "rkau_desktop_wav_writer_close");
```

A test can render a known event and compare the file with an earlier one;
the render is the same for the same seed and the same calls.

## The mix while the game runs

- `rkau_bus_set_paused` pauses or resumes a bus and all buses below it at
  the next update. Paused sounds keep their play position.
- `rkau_instance_set_paused` pauses or resumes one instance in the same way.
  An instance plays only when neither it nor its bus is paused.
- `rkau_bus_set_volume` sets the player volume of a bus, for the sliders of a
  settings screen.
- `rkau_bus_stop_all` stops all sounds on a bus and on the buses below it,
  with a fade as `rkau_instance_stop`. The echoes of a reverb die away.
- `rkau_snapshot_set_active` turns a snapshot on or off. Its fade moves with
  the time of `rkau_context_update`.
- `rkau_context_set_mono` turns the mono output on or off, for a player who
  hears with one ear.

The loop above uses a snapshot and a bus pause for a pause menu, and pauses
one alarm.

The player volume goes from 0 (silence) to 1 (the volume of the mix), so a
player can only make a bus quieter. The bus plays at its volume of the mix
file, times the player volume. The snapshots, the ducking and a reload of the
mix file change the first one and leave the player volume as it is. A volume
is a gain: half of it is only 6 dB quieter. So do not give the position of a
slider as it is, but its square:

<!-- example: tests/docs/guide.c#volume -->
```c
/* Sets the volume of a bus from a slider of the settings screen, which goes
 * from 0 to 1. The square of the position makes the steps of the slider sound
 * more even: the middle is 12 dB quieter. */
static void set_player_volume(rkau_context* context, rkau_bus_id bus, float slider) {
    check(rkau_bus_set_volume(context, bus, slider * slider), "rkau_bus_set_volume");
}
```

The library does not save the volumes. The game keeps the slider positions in
its settings, and sets the volumes after `rkau_mix_load`.

A player who hears with one ear, or who uses one earphone, misses each sound
that plays on the other side. So a settings screen should have a switch for
the mono output:

<!-- example: tests/docs/guide.c#mono -->
```c
/* Turns the mono output on or off, from a switch of the settings screen. */
static void set_mono_output(rkau_context* context, bool mono) {
    check(rkau_context_set_mono(context, mono ? 1 : 0), "rkau_context_set_mono");
}
```

Front left and front right then both play half of the sum of all speakers. The
low frequency channel is not in the sum and plays as before, and the other
speakers of 5.1 and 7.1 are silent. A stereo output never gets a higher peak.
A sound in the middle keeps its level, and a sound that was on one speaker
only plays 6 dB quieter there, and as loud on the other one. The sum of 5.1 or
7.1 speakers can be higher than each of them, so give such a mix a
[limiter](mix-files.md#limiter): it works on the mono signal. The change takes 20 ms, a reload of the mix file does not change
it, and the library does not save it.

At the end of a level, the game stops the sounds of its world and lets the
music play on:

<!-- example: tests/docs/guide.c#level-end -->
```c
    /* The level ends: all sounds of the game world fade out in 0.5 s. */
    check(rkau_bus_stop_all(context, game, 0.5f), "stop game");
    check(rkau_context_update(context, 1.0f / 60.0f), "rkau_context_update");
```

## Streams

The load mode `stream` reads a sound file in blocks while it plays, through
the stream interface of the game (`rkau_stream_interface`): `open`, `read`
and `close`. The library calls them on the game thread, in
`rkau_event_file_load`, `rkau_file_play`, `rkau_file_changed`,
`rkau_context_update` and `rkau_context_destroy`. The game does each read on any
thread, and then calls
`rkau_stream_read_complete` from any thread.

The desktop helpers have a stream interface on the file system, which does its
reads on one thread:

- `rkau_desktop_streams_create` makes the streams and starts the thread. Their
  paths use the root folder of the desktop files.
- `rkau_desktop_streams_get_interface` gives their functions for
  `rkau_context_desc.streams`.
- `rkau_desktop_streams_stop` ends the thread. Call it before
  `rkau_context_destroy`, which does nothing while a read is not complete.
- `rkau_desktop_streams_destroy` destroys them, after the contexts that use
  them.

<!-- example: tests/docs/streamed_music.c#create -->
```c
    rkau_desktop_files* files = NULL;
    rkau_desktop_streams* streams = NULL;
    check(rkau_desktop_files_create(folder, strlen(folder), &files), "rkau_desktop_files_create");
    check(rkau_desktop_streams_create(files, &streams), "rkau_desktop_streams_create");
    check(rkau_desktop_files_get_interface(files, &desc.files), "files");
    check(rkau_desktop_streams_get_interface(streams, &desc.streams), "streams");

    rkau_context* context = NULL;
    check(rkau_context_create(&desc, &context), "rkau_context_create");
```

<!-- example: tests/docs/streamed_music.c#destroy -->
```c
    /* First close the audio device, so that no thread renders. */
    check(rkau_desktop_streams_stop(streams), "rkau_desktop_streams_stop");
    check(rkau_context_destroy(context), "rkau_context_destroy");
    rkau_desktop_streams_destroy(streams);
    rkau_desktop_files_destroy(files);
```

The watch of the desktop helpers does not watch these files. Each play opens
its file again, so the next play uses a changed file. When the sound has a part
after its loop, call `rkau_file_changed` for the changed file.

A game with a package file writes its own stream interface. This one reads at
once, in the `read` call:

<!-- example: tests/docs/guide.c#streams -->
```c
/* A stream interface on the C standard library. It reads each block at once
 * and completes the read inside `read`. A game with a thread for file reads
 * gives the read to that thread, which calls rkau_stream_read_complete. */
typedef struct stdio_streams {
    const char* folder;
} stdio_streams;

static rkau_result stream_open(void* user_data, const char* path, size_t path_length,
                               void** out_stream, uint64_t* out_size) {
    const stdio_streams* streams = user_data;
    char full_path[1024];
    int length =
        snprintf(full_path, sizeof(full_path), "%s/%.*s", streams->folder, (int)path_length, path);
    if (length < 0 || (size_t)length >= sizeof(full_path)) {
        return RKAU_ERROR_FILE_READ;
    }
    FILE* file = fopen(full_path, "rb");
    if (file == NULL) {
        return RKAU_ERROR_FILE_READ;
    }
    long size = -1;
    if (fseek(file, 0, SEEK_END) == 0) {
        size = ftell(file);
    }
    if (size < 0) {
        fclose(file);
        return RKAU_ERROR_FILE_READ;
    }
    *out_stream = file;
    *out_size = (uint64_t)size;
    return RKAU_OK;
}

static rkau_result stream_read(void* user_data, void* stream, uint64_t offset, void* buffer,
                               size_t size, rkau_stream_request* request) {
    (void)user_data;
    FILE* file = stream;
    size_t done = 0;
    rkau_result result = RKAU_ERROR_FILE_READ;
    if (offset <= (uint64_t)LONG_MAX && fseek(file, (long)offset, SEEK_SET) == 0) {
        done = fread(buffer, 1, size, file);
        result = done == size ? RKAU_OK : RKAU_ERROR_FILE_READ;
    }
    rkau_stream_read_complete(request, result, done);
    return RKAU_OK;
}

static void stream_close(void* user_data, void* stream) {
    (void)user_data;
    fclose(stream);
}
```

The fields `max_streams`, `stream_block_size` and `stream_blocks_ahead` of
`rkau_context_desc` set the memory of the streams. A read that is not
complete in time plays silence until it is. [Threads](threads.md) tells
more.

A stream with a start position or with loop points can read some blocks again
before it starts, to find the place in the file. So with slow reads it starts
some updates later than a stream from the start of its file. The first play of
an Ogg Vorbis stream reads the end of the file for its length, so it starts about
one update later. The first play of a stream with a part after its loop also reads the start of that part, and
keeps it in memory for all plays of the sound. With the default blocks, it
lasts 0.43 seconds in stereo at 48 kHz: when the reads for the rest take longer
than that, the part after the loop has a gap.

The first play of an MP3 file that loops, with a variable bit rate or with no
header of LAME or FFmpeg, counts the MP3 frames of the file before it starts.
With a variable bit rate and no loop, a start position is only near the frame:
[MP3 streams](event-files.md#mp3-streams) tells when.

## Hot reload

`rkau_file_changed` loads a changed file of the context again: an event file,
the mix file or a sound file. The player hears the new data from the next
update on, and a file with an error changes nothing
([adr/0017-hot-reload.md](adr/0017-hot-reload.md)). The library does not
watch files itself. The watch of the desktop helpers finds the changed
files:

- `rkau_desktop_watch_create` makes a watch around desktop files.
- `rkau_desktop_watch_get_interface` gives its file interface for
  `rkau_context_desc.files`: it records each file that the context loads.
- `rkau_desktop_watch_poll` gives the next recorded file that changed.
  Call it in each frame, before `rkau_context_update`.
- `rkau_desktop_watch_destroy` destroys it, after the context.

The start of the [game loop](#the-game-loop) above polls the watch. Ids and
handles stay valid after a reload.

## Plug-ins

`rkau_effect_register` adds an effect plug-in (own sound processing on a
bus), and `rkau_decoder_register` adds a decoder plug-in (an own sound file
format). Register them after `rkau_context_create`, before the files that
use them load. [Plug-ins](plugins.md) shows an example of each.

## Debug data

The functions of `rakit_audio_debug.h` show what the library does, for a
debug panel of the game. They are for the game thread
([adr/0019-debug-data.md](adr/0019-debug-data.md)).

`rkau_debug_enable` turns on the render times, the play positions and the bus
levels. The render times and the levels cost time on the audio thread. The
render times
need a clock; `rkau_desktop_clock_get` gives the steady clock of the
operating system.

<!-- example: tests/docs/guide.c#debug-enable -->
```c
    rkau_debug_desc debug;
    memset(&debug, 0, sizeof(debug));
    debug.struct_size = sizeof(debug);
    debug.flags = RKAU_DEBUG_ALL;
    check(rkau_desktop_clock_get(&debug.clock), "rkau_desktop_clock_get");
    check(rkau_debug_enable(context, &debug), "rkau_debug_enable");
```

The audio thread collects the data in windows of 100 ms of output, and the
get functions read the last complete window:

- `rkau_debug_get_render_times`: the time of the render calls, and the load
  (1 means that the render takes all of the real time).
- `rkau_debug_get_voices`: one row for each live instance and each layer of
  the music, with its event or piece of music, bus, state, loudness and play position.
- `rkau_debug_get_bus_levels`: the peak and RMS level of each channel of a
  bus, and its player volume.
- `rkau_debug_get_memory`: the memory of the context with one memory tag.
- `rkau_debug_get_pool`: the use of one fixed-size pool. When a pool is
  often full, give it more room in `rkau_context_desc`.
- `rkau_debug_get_counters`: the stream underruns and the dropped markers,
  which the game must fix.

The memory, the pools and the counters are always on.

<!-- example: tests/docs/guide.c#debug -->
```c
static void print_debug(const rkau_context* context, rkau_bus_id master) {
    rkau_debug_render_times times;
    memset(&times, 0, sizeof(times));
    times.struct_size = sizeof(times);
    check(rkau_debug_get_render_times(context, &times), "rkau_debug_get_render_times");
    printf("render: %u calls in 100 ms, %.1f us on average, load %.3f\n", times.window_calls,
           (double)times.average_microseconds, (double)times.average_load);

    rkau_debug_voice voices[16];
    memset(voices, 0, sizeof(voices));
    voices[0].struct_size = sizeof(voices[0]);
    uint32_t count = 0;
    check(rkau_debug_get_voices(context, voices, 16, &count), "rkau_debug_get_voices");
    for (uint32_t i = 0; i < count && i < 16; ++i) {
        printf("voice: %.*s on %.*s at %.1f dB\n", (int)voices[i].event_name_length,
               voices[i].event_name, (int)voices[i].bus_name_length, voices[i].bus_name,
               (double)voices[i].loudness_db);
    }

    rkau_debug_bus_levels levels;
    memset(&levels, 0, sizeof(levels));
    levels.struct_size = sizeof(levels);
    check(rkau_debug_get_bus_levels(context, master, &levels), "rkau_debug_get_bus_levels");
    printf("master: peak %.3f, rms %.3f\n", (double)levels.peak[0], (double)levels.rms[0]);

    uint64_t bytes = 0;
    for (rkau_memory_tag tag = RKAU_MEMORY_TAG_CONTEXT; tag <= RKAU_MEMORY_TAG_PLUGIN; ++tag) {
        rkau_debug_memory memory;
        memset(&memory, 0, sizeof(memory));
        memory.struct_size = sizeof(memory);
        check(rkau_debug_get_memory(context, tag, &memory), "rkau_debug_get_memory");
        bytes += memory.current_bytes;
    }
    printf("memory: %llu KiB\n", (unsigned long long)(bytes / 1024u));

    rkau_debug_pool_use instances;
    memset(&instances, 0, sizeof(instances));
    instances.struct_size = sizeof(instances);
    check(rkau_debug_get_pool(context, RKAU_DEBUG_POOL_INSTANCES, &instances),
          "rkau_debug_get_pool");
    printf("instances: %u of %u, at most %u\n", instances.used, instances.size,
           instances.peak_used);

    rkau_debug_counters counters;
    memset(&counters, 0, sizeof(counters));
    counters.struct_size = sizeof(counters);
    check(rkau_debug_get_counters(context, &counters), "rkau_debug_get_counters");
    if (counters.stream_underruns != 0 || counters.dropped_markers != 0) {
        printf("underruns: %llu, dropped markers: %llu\n",
               (unsigned long long)counters.stream_underruns,
               (unsigned long long)counters.dropped_markers);
    }
}
```

## The SDL3 backend adapter

The functions of `rakit_audio_sdl3.h` play a context on the default audio
device of SDL3. The game calls `SDL_Init` with `SDL_INIT_AUDIO` first.

- `rkau_sdl3_get_default_format` gives a sample rate and a channel count for
  the context from the default device.
- `rkau_sdl3_device_open` opens the device for a context and starts it. From
  then on, the audio thread of SDL3 calls `rkau_context_render`. When the
  default device changes, for example to headphones, the sound moves there.
- `rkau_sdl3_device_close` stops and closes the device. Call it before
  `rkau_context_destroy`.
- `rkau_sdl3_get_clock` gives the clock of the input events of SDL3, for
  `rkau_context_desc.clock` ([the beat](#the-beat)).
- `rkau_sdl3_device_get_delay` gives an estimate of the delay of the device, for
  `rkau_context_set_output_delay`. It is the time of one buffer: SDL3 does not
  know what the system adds after it.

[Getting started](getting-started.md#the-first-sound) has a full program.
