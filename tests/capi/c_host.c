/* A minimal host written in C. */
#include "c_heap_allocator.h"
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_audio_desktop.h"
#include "rakit_audio_sdl3.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void host_notify(void* user_data, const rkau_notification* notification) {
    (void)notification;
    ++*(int*)user_data;
}

int main(void) {
    if (rkau_get_version() != RKAU_VERSION) {
        fprintf(stderr, "library version does not match header version\n");
        return 1;
    }

    int live_blocks = 0;
    rkau_context_desc desc;
    memset(&desc, 0, sizeof(desc));
    desc.struct_size = sizeof(desc);
    desc.version = RKAU_VERSION;
    desc.sample_rate = 48000;
    desc.channel_count = 2;
    desc.allocator.user_data = &live_blocks;
    desc.allocator.allocate = c_heap_allocate;
    desc.allocator.deallocate = c_heap_deallocate;
    int notifications = 0;
    desc.random_seed = 42u;
    desc.notifications.user_data = &notifications;
    desc.notifications.notify = host_notify;
    rkau_context* context = NULL;
    if (rkau_context_create(&desc, &context) != RKAU_OK) {
        fprintf(stderr, "rkau_context_create failed\n");
        return 1;
    }

    float frames[2 * 64];
    for (size_t i = 0; i < sizeof(frames) / sizeof(frames[0]); ++i) {
        frames[i] = 1.0f;
    }
    if (rkau_context_render(context, frames, 64) != RKAU_OK) {
        fprintf(stderr, "rkau_context_render failed\n");
        return 1;
    }
    for (size_t i = 0; i < sizeof(frames) / sizeof(frames[0]); ++i) {
        if (frames[i] != 0.0f) {
            fprintf(stderr, "the render is not silent\n");
            return 1;
        }
    }
    rkau_instance_state state = RKAU_INSTANCE_STATE_PLAYING;
    if (rkau_instance_get_state(context, 0, &state) != RKAU_ERROR_INVALID_ARGUMENT ||
        state != RKAU_INSTANCE_STATE_ENDED ||
        rkau_instance_stop(context, 0, RKAU_FADE_EVENT) != RKAU_ERROR_INVALID_ARGUMENT) {
        fprintf(stderr, "a handle of 0 is not rejected\n");
        return 1;
    }
    rkau_bus_id master = 0;
    if (rkau_bus_find(context, "master", 6, &master) != RKAU_OK || master == 0 ||
        rkau_bus_set_paused(context, master, 1) != RKAU_OK ||
        rkau_mix_load(context, "mix.toml", 8) != RKAU_ERROR_INVALID_ARGUMENT) {
        fprintf(stderr, "the master bus does not work without a mix\n");
        return 1;
    }
    rkau_snapshot_id snapshot = 7u;
    if (rkau_snapshot_find(context, "pause", 5, &snapshot) != RKAU_ERROR_NOT_FOUND ||
        snapshot != 0u ||
        rkau_snapshot_set_active(context, 1u, 1u) != RKAU_ERROR_INVALID_ARGUMENT) {
        fprintf(stderr, "a snapshot call with no mix did not fail\n");
        return 1;
    }
    rkau_param_id param = 7u;
    uint32_t value = 7u;
    if (rkau_param_find(context, "speed", 5, &param) != RKAU_ERROR_NOT_FOUND || param != 0u ||
        rkau_param_find_value(context, 1u, "fast", 4, &value) != RKAU_ERROR_INVALID_ARGUMENT ||
        value != 0u || rkau_event_set_param(context, 1u, 1u, 0.5f) != RKAU_ERROR_INVALID_ARGUMENT ||
        rkau_instance_set_param(context, 0, 1u, 0.5f) != RKAU_ERROR_INVALID_ARGUMENT) {
        fprintf(stderr, "a game parameter call with no events did not fail\n");
        return 1;
    }
    if (rkau_context_update(context, 0.0f) != RKAU_OK || notifications != 0) {
        fprintf(stderr, "an update with no instances gave a notification\n");
        return 1;
    }
    rkau_debug_desc debug;
    memset(&debug, 0, sizeof debug);
    debug.struct_size = sizeof debug;
    debug.flags = RKAU_DEBUG_ALL;
    rkau_debug_memory memory;
    memset(&memory, 0, sizeof memory);
    memory.struct_size = sizeof memory;
    if (rkau_desktop_clock_get(&debug.clock) != RKAU_OK ||
        rkau_debug_enable(context, &debug) != RKAU_OK ||
        rkau_debug_get_memory(context, RKAU_MEMORY_TAG_CONTEXT, &memory) != RKAU_OK ||
        memory.current_bytes == 0u) {
        fprintf(stderr, "the debug tools do not work from C\n");
        return 1;
    }
    rkau_context_destroy(context);
    if (rkau_desktop_wav_writer_close(NULL) != RKAU_OK) {
        fprintf(stderr, "rkau_desktop_wav_writer_close does not accept null\n");
        return 1;
    }
    rkau_desktop_files* files = NULL;
    rkau_file_interface file_interface;
    rkau_desktop_streams* streams = NULL;
    rkau_stream_interface stream_interface;
    if (rkau_desktop_files_create("assets", 6, &files) != RKAU_OK ||
        rkau_desktop_files_get_interface(files, &file_interface) != RKAU_OK ||
        file_interface.load == NULL || rkau_desktop_streams_create(files, &streams) != RKAU_OK ||
        rkau_desktop_streams_get_interface(streams, &stream_interface) != RKAU_OK ||
        stream_interface.open == NULL || rkau_desktop_streams_stop(streams) != RKAU_OK ||
        rkau_desktop_streams_destroy(streams) != RKAU_OK ||
        rkau_desktop_files_destroy(files) != RKAU_OK) {
        fprintf(stderr, "the desktop files or streams do not work from C\n");
        return 1;
    }
    if (live_blocks != 0) {
        fprintf(stderr, "%d blocks are not released\n", live_blocks);
        return 1;
    }
    /* The C linkage of the build options function. */
    (void)rkau_get_build_options();
    return 0;
}
