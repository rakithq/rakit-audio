/* A minimal host written in C. */
#include "rakit_audio.h"
#include "rakit_audio_desktop.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A heap allocator that keeps the start of each heap block in front of the
 * aligned block. */
static void* host_allocate(void* user_data, size_t size, size_t alignment, rkau_memory_tag tag) {
    (void)tag;
    ++*(int*)user_data;
    unsigned char* base = malloc(size + alignment + sizeof(void*));
    if (base == NULL) {
        return NULL;
    }
    uintptr_t start = (uintptr_t)(base + sizeof(void*));
    start = (start + alignment - 1u) & ~(uintptr_t)(alignment - 1u);
    memcpy((unsigned char*)start - sizeof(void*), &base, sizeof(void*));
    return (void*)start;
}

static void host_deallocate(void* user_data, void* memory, size_t size, size_t alignment,
                            rkau_memory_tag tag) {
    (void)size;
    (void)alignment;
    (void)tag;
    --*(int*)user_data;
    void* base = NULL;
    memcpy(&base, (unsigned char*)memory - sizeof(void*), sizeof(void*));
    free(base);
}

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
    desc.allocator.allocate = host_allocate;
    desc.allocator.deallocate = host_deallocate;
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
    if (rkau_context_update(context, 0.0f) != RKAU_OK || notifications != 0) {
        fprintf(stderr, "an update with no instances gave a notification\n");
        return 1;
    }
    rkau_context_destroy(context);
    if (rkau_desktop_wav_writer_close(NULL) != RKAU_OK) {
        fprintf(stderr, "rkau_desktop_wav_writer_close does not accept null\n");
        return 1;
    }
    if (live_blocks != 0) {
        fprintf(stderr, "%d blocks are not released\n", live_blocks);
        return 1;
    }
    return 0;
}
