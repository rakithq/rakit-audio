/* A minimal host written in C. */
#include "c_heap_allocator.h"
#include "rakit_audio.h"
#include "rakit_audio_desktop.h"
#include "rakit_audio_sdl3.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    rkau_context_destroy(context);
    if (rkau_desktop_wav_writer_close(NULL) != RKAU_OK) {
        fprintf(stderr, "rkau_desktop_wav_writer_close does not accept null\n");
        return 1;
    }
    rkau_desktop_files* files = NULL;
    rkau_file_interface file_interface;
    if (rkau_desktop_files_create("assets", 6, &files) != RKAU_OK ||
        rkau_desktop_files_get_interface(files, &file_interface) != RKAU_OK ||
        file_interface.load == NULL || rkau_desktop_files_destroy(files) != RKAU_OK) {
        fprintf(stderr, "the desktop file interface does not work from C\n");
        return 1;
    }
    if (live_blocks != 0) {
        fprintf(stderr, "%d blocks are not released\n", live_blocks);
        return 1;
    }
    return 0;
}
