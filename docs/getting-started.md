# Getting started

This page adds Rakit Audio to a game with CMake, and plays a first sound on
the default audio device through the SDL3 backend adapter. The
[C API guide](c-api.md) then shows all parts of the library.

## What you need

- CMake 3.28 or later and Ninja.
- A C++23 compiler with `std::expected`: MSVC 2022 17.3, GCC 13, Clang 19,
  Apple Clang 15, or later. The game itself can be in C: the API is C11.
- SDL3 3.2 or later for the SDL3 backend adapter. The core library does not
  need SDL3: a game with its own audio output calls `rkau_context_render`
  itself (see [the threads guide](threads.md)).

## Add the library to your project

Get the source with `FetchContent`, and turn on the SDL3 backend adapter.
Put the SHA-256 of the archive in `URL_HASH`, so that CMake uses only that
archive:

```cmake
include(FetchContent)
set(RAKIT_AUDIO_BUILD_SDL3 ON)
FetchContent_Declare(rakit_audio
    URL https://github.com/rakithq/rakit-audio/archive/refs/tags/v0.4.0.tar.gz
    URL_HASH SHA256=<the SHA-256 of the archive>
    EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(rakit_audio)

add_executable(game main.c)
target_link_libraries(game PRIVATE
    rakit::audio rakit::audio_desktop rakit::audio_sdl3 SDL3::SDL3)
# The static Rakit Audio libraries need the C++ standard library.
set_target_properties(game PROPERTIES LINKER_LANGUAGE CXX)
```

The libraries are:

| Target | Header | What it does |
| --- | --- | --- |
| `rakit::audio` | `rakit_audio.h`, `rakit_audio_debug.h` | The library: events, mix, 3D sound, hot reload, plug-ins, debug data. It calls no function of the operating system. |
| `rakit::audio_desktop` | `rakit_audio_desktop.h` | Optional helpers for Windows, Linux and macOS: a file interface on the file system, streams from the disk, a file watch for hot reload, a WAV writer and a clock. |
| `rakit::audio_sdl3` | `rakit_audio_sdl3.h` | Optional: plays a context on the default audio device of SDL3. |

CMake finds SDL3 with `find_package(SDL3)`. Set `SDL3_DIR` or `SDL3_ROOT`
when it cannot find it, or make an `SDL3::SDL3` target before
`FetchContent_MakeAvailable`, for example with `FetchContent` of SDL3. On
Windows, copy `SDL3.dll` next to your program.

## An event file

The game plays sound events by name. A sound designer writes the events in
TOML files: the sound files of each event, and how they play. This file has
one event with one sound file, `sounds/beep.wav`, in a folder next to the
event file:

<!-- example: tests/docs/data/first_sound.toml -->
```toml
[events.beep]
sounds = ["sounds/beep.wav"]
```

[Event files](event-files.md) tells all keys of an event. A mix file adds
buses, effects and snapshots: see [mix files](mix-files.md).

## The first sound

The library gets all of its memory from an allocator of the game. This one
uses the C heap:

<!-- example: tests/docs/heap_allocator.h -->
```c
/* A host allocator on the C heap, for rkau_context_desc.allocator. malloc
 * does not take an alignment, so each block is larger: the aligned block
 * starts after the start of the heap block, which free needs, is kept in
 * front of it. */
#ifndef RAKIT_AUDIO_DOCS_HEAP_ALLOCATOR_H
#define RAKIT_AUDIO_DOCS_HEAP_ALLOCATOR_H

#include "rakit_audio.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static void* heap_allocate(void* user_data, size_t size, size_t alignment, rkau_memory_tag tag) {
    (void)user_data;
    (void)tag;
    unsigned char* base = malloc(size + alignment + sizeof(void*));
    if (base == NULL) {
        return NULL;
    }
    uintptr_t start = (uintptr_t)(base + sizeof(void*));
    start = (start + alignment - 1u) & ~(uintptr_t)(alignment - 1u);
    memcpy((unsigned char*)start - sizeof(void*), &base, sizeof(void*));
    return (void*)start;
}

static void heap_deallocate(void* user_data, void* memory, size_t size, size_t alignment,
                            rkau_memory_tag tag) {
    (void)user_data;
    (void)size;
    (void)alignment;
    (void)tag;
    void* base = NULL;
    memcpy(&base, (unsigned char*)memory - sizeof(void*), sizeof(void*));
    free(base);
}

#endif /* RAKIT_AUDIO_DOCS_HEAP_ALLOCATOR_H */
```

This program makes a context in the format of the default audio device,
loads the event file through the desktop file interface, plays the event,
and opens the device. Then it calls `rkau_context_update` in each frame of
its game loop until the notification callback tells that the sound ended:

<!-- example: tests/docs/first_sound.c -->
```c
/* Plays one sound event on the default audio device, and stops when the
 * sound ends. Give the folder of first_sound.toml as the argument. */
#include "heap_allocator.h"
#include "rakit_audio.h"
#include "rakit_audio_desktop.h"
#include "rakit_audio_sdl3.h"

#include <SDL3/SDL.h>

#include <stdio.h>
#include <string.h>

/* The notification callback: the game thread gets it in rkau_context_update. */
static void on_notification(void* user_data, const rkau_notification* notification) {
    if (notification->type == RKAU_NOTIFICATION_ENDED) {
        *(int*)user_data = 1;
    }
}

/* The diagnostics callback: warnings and errors in the files. */
static void on_diagnostic(void* user_data, const rkau_diagnostic* diagnostic) {
    (void)user_data;
    fprintf(stderr, "%.*s:%u:%u: %.*s\n", (int)diagnostic->file_length, diagnostic->file,
            diagnostic->line, diagnostic->column, (int)diagnostic->message_length,
            diagnostic->message);
}

int main(int argc, char** argv) {
    const char* folder = argc > 1 ? argv[1] : ".";
    if (!SDL_Init(SDL_INIT_AUDIO)) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    uint32_t sample_rate = 0;
    uint32_t channel_count = 0;
    rkau_desktop_files* files = NULL;
    if (rkau_sdl3_get_default_format(&sample_rate, &channel_count) != RKAU_OK ||
        rkau_desktop_files_create(folder, strlen(folder), &files) != RKAU_OK) {
        fprintf(stderr, "no audio device or no memory\n");
        SDL_Quit();
        return 1;
    }

    int ended = 0;
    rkau_context_desc desc;
    memset(&desc, 0, sizeof(desc));
    desc.struct_size = sizeof(desc);
    desc.version = RKAU_VERSION;
    desc.sample_rate = sample_rate;
    desc.channel_count = channel_count;
    desc.allocator.allocate = heap_allocate;
    desc.allocator.deallocate = heap_deallocate;
    rkau_desktop_files_get_interface(files, &desc.files);
    desc.diagnostics.report = on_diagnostic;
    desc.notifications.user_data = &ended;
    desc.notifications.notify = on_notification;

    rkau_context* context = NULL;
    rkau_event_id beep = 0;
    rkau_sdl3_device* device = NULL;
    int status = 1;
    if (rkau_context_create(&desc, &context) == RKAU_OK &&
        rkau_event_file_load(context, "first_sound.toml", 16) == RKAU_OK &&
        rkau_event_find(context, "beep", 4, &beep) == RKAU_OK &&
        rkau_event_play(context, beep, NULL) == RKAU_OK &&
        rkau_sdl3_device_open(context, sample_rate, channel_count, &device) == RKAU_OK) {
        /* The game loop: one update in each frame, here for 5 seconds at
         * most. */
        for (int frame = 0; frame < 300 && !ended; ++frame) {
            rkau_context_update(context, 1.0f / 60.0f);
            SDL_Delay(16);
        }
        status = ended ? 0 : 1;
    }
    if (status != 0) {
        fprintf(stderr, "the beep did not play\n");
    }
    rkau_sdl3_device_close(device);
    rkau_context_destroy(context);
    rkau_desktop_files_destroy(files);
    SDL_Quit();
    return status;
}
```

Some points of the program:

- Set all fields of a description struct to zero first, then set
  `struct_size` and `version`. A field that stays zero gets its default.
- All strings of the API have a length and no terminating zero.
- Each function that can fail gives an `rkau_result`. `RKAU_OK` is 0.
- A play starts at the next `rkau_context_update`. The SDL3 adapter calls
  `rkau_context_render` on the audio thread of SDL3.
- Close the device before you destroy the context: after the close, the
  audio thread does not use the context any more.

The tests of the library build and run this program (with the dummy audio
driver of SDL3), so the code on this page works with this version. The tiny
sample ([samples/tiny/main.c](../samples/tiny/main.c)) is a larger program
of the same kind, with keys and hot reload, and the sound test room
([samples/room](../samples/room/README.md)) uses all parts of the library.

## Stream music from the disk

By default, a sound file stays in memory. Long music takes much memory, so let
it stream: the library then keeps only some blocks of the file, and reads the
next ones while the music plays. Give the event the load mode `stream`:

<!-- example: tests/docs/data/streamed_music.toml -->
```toml
[events.music]
sounds = ["sounds/music.wav"]
load = "stream"
loop = true
```

The desktop streams read the blocks on a thread of their own, so a slow disk
does not stop the game thread. Make them after the desktop files, and give
their interface to the context:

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

At the end of the game, stop the streams before you destroy the context:

<!-- example: tests/docs/streamed_music.c#destroy -->
```c
    /* First close the audio device, so that no thread renders. */
    check(rkau_desktop_streams_stop(streams), "rkau_desktop_streams_stop");
    check(rkau_context_destroy(context), "rkau_context_destroy");
    rkau_desktop_streams_destroy(streams);
    rkau_desktop_files_destroy(files);
```

A context with a stream read that is not complete cannot be destroyed. The stop
completes all reads. [Threads](threads.md#streams-on-the-read-thread-of-the-desktop-helpers)
tells more.

A file that no event file names, such as a music file of the player, plays by its
path: see [Play a file by its path](c-api.md#play-a-file-by-its-path).

## Next steps

- [Event files](event-files.md): variants, random volume and pitch, loops,
  game parameters, 3D sound.
- [Mix files](mix-files.md): buses, filters, reverb, ducking and snapshots.
- [C API guide](c-api.md): each function of the headers, by topic.
- [Threads](threads.md): which thread calls which function, and the stream
  interface.
- [Voice-over in more languages](voice-over-languages.md).
- [Plug-ins](plugins.md): own effects and sound file formats.
