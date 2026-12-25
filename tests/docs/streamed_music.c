/* The streams of docs/getting-started.md and docs/c-api.md: music that the
 * desktop streams read from the disk while it plays. It needs no audio
 * device, and stops when it hears the music. Give the folder of
 * streamed_music.toml as the argument. */
#include "heap_allocator.h"
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_audio_desktop.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The calls that failed. */
static int problems = 0;

static void check(rkau_result result, const char* call) {
    if (result != RKAU_OK) {
        fprintf(stderr, "%s failed with %d\n", call, (int)result);
        ++problems;
    }
}

/* Updates and renders until there is sound. Gives 0 after 20 seconds with no
 * sound. */
static int hear_sound(rkau_context* context) {
    rkau_debug_clock clock;
    check(rkau_desktop_clock_get(&clock), "rkau_desktop_clock_get");
    const uint64_t start = clock.now(clock.user_data);
    float frames[2 * 800];
    while (problems == 0 && clock.now(clock.user_data) - start < 20000000000u) {
        check(rkau_context_update(context, 1.0f / 60.0f), "rkau_context_update");
        check(rkau_context_render(context, frames, 800), "rkau_context_render");
        for (int sample = 0; sample < 2 * 800; ++sample) {
            if (fabsf(frames[sample]) > 0.01f) {
                return 1;
            }
        }
    }
    return 0;
}

int main(int argc, char** argv) {
    const char* folder = argc > 1 ? argv[1] : ".";
    rkau_context_desc desc;
    memset(&desc, 0, sizeof(desc));
    desc.struct_size = sizeof(desc);
    desc.version = RKAU_VERSION;
    desc.sample_rate = 48000;
    desc.channel_count = 2;
    desc.allocator.allocate = heap_allocate;
    desc.allocator.deallocate = heap_deallocate;

    /* doc-part: create */
    rkau_desktop_files* files = NULL;
    rkau_desktop_streams* streams = NULL;
    check(rkau_desktop_files_create(folder, strlen(folder), &files), "rkau_desktop_files_create");
    check(rkau_desktop_streams_create(files, &streams), "rkau_desktop_streams_create");
    check(rkau_desktop_files_get_interface(files, &desc.files), "files");
    check(rkau_desktop_streams_get_interface(streams, &desc.streams), "streams");

    rkau_context* context = NULL;
    check(rkau_context_create(&desc, &context), "rkau_context_create");
    /* doc-part-end */

    rkau_event_id music = 0;
    check(rkau_event_file_load(context, "streamed_music.toml", 19), "rkau_event_file_load");
    check(rkau_event_find(context, "music", 5, &music), "rkau_event_find");
    check(rkau_event_play(context, music, NULL), "rkau_event_play");
    if (hear_sound(context)) {
        printf("the music plays\n");
    } else {
        ++problems;
    }

    /* doc-part: destroy */
    /* First close the audio device, so that no thread renders. */
    check(rkau_desktop_streams_stop(streams), "rkau_desktop_streams_stop");
    check(rkau_context_destroy(context), "rkau_context_destroy");
    rkau_desktop_streams_destroy(streams);
    rkau_desktop_files_destroy(files);
    /* doc-part-end */
    return problems == 0 ? 0 : 1;
}
