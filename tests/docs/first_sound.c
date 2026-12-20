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
