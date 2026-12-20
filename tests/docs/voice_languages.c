/* The example of docs/voice-over-languages.md: a file interface that reads
 * voice files in the language of the player, and a change of the language
 * while the game runs: from English to German, then to French, which has
 * no file for the line "hello". Give the folder of dialog.toml as the
 * argument. */
#include "heap_allocator.h"
#include "rakit_audio.h"
#include "rakit_audio_desktop.h"

#include <stdio.h>
#include <string.h>

/* doc-part: interface */
#define MAX_VOICE_FILES 64
#define MAX_PATH_LENGTH 256

/* A file interface around another one. A path with a folder "voice" opens
 * the file in the folder of the language: "voice/hello.wav" opens
 * "voice/de/hello.wav". It keeps the paths of the voice files that the
 * context loaded, so that it can tell the context about a change. */
typedef struct language_files {
    rkau_file_interface inner;
    const char* language;
    char voice_paths[MAX_VOICE_FILES][MAX_PATH_LENGTH];
    size_t voice_path_lengths[MAX_VOICE_FILES];
    size_t voice_count;
} language_files;

/* Gives the place after "voice/" in the path, or 0 when the path has no
 * folder "voice". */
static size_t voice_folder_end(const char* path, size_t length) {
    for (size_t i = 0; i + 6 <= length; ++i) {
        if ((i == 0 || path[i - 1] == '/') && memcmp(path + i, "voice/", 6) == 0) {
            return i + 6;
        }
    }
    return 0;
}

/* Keeps the path of a voice file. Gives 0 when there is no room: then the
 * file could not change its language, so its load fails. */
static int remember_voice_path(language_files* files, const char* path, size_t length) {
    for (size_t i = 0; i < files->voice_count; ++i) {
        if (files->voice_path_lengths[i] == length &&
            memcmp(files->voice_paths[i], path, length) == 0) {
            return 1;
        }
    }
    if (files->voice_count == MAX_VOICE_FILES || length > MAX_PATH_LENGTH) {
        return 0;
    }
    memcpy(files->voice_paths[files->voice_count], path, length);
    files->voice_path_lengths[files->voice_count] = length;
    ++files->voice_count;
    return 1;
}

static rkau_result language_load(void* user_data, const char* path, size_t path_length,
                                 const void** out_data, size_t* out_size) {
    language_files* files = user_data;
    const size_t folder_end = voice_folder_end(path, path_length);
    if (folder_end == 0) {
        return files->inner.load(files->inner.user_data, path, path_length, out_data, out_size);
    }
    char language_path[MAX_PATH_LENGTH];
    const int length =
        snprintf(language_path, sizeof(language_path), "%.*s%s/%.*s", (int)folder_end, path,
                 files->language, (int)(path_length - folder_end), path + folder_end);
    if (length < 0 || (size_t)length >= sizeof(language_path) ||
        !remember_voice_path(files, path, path_length)) {
        fprintf(stderr, "no room for the voice file %.*s\n", (int)path_length, path);
        return RKAU_ERROR_FILE_READ;
    }
    const rkau_result result = files->inner.load(files->inner.user_data, language_path,
                                                 (size_t)length, out_data, out_size);
    printf("%s %s\n", result == RKAU_OK ? "load" : "no file", language_path);
    return result;
}

static void language_release(void* user_data, const void* data, size_t size) {
    language_files* files = user_data;
    files->inner.release(files->inner.user_data, data, size);
}
/* doc-part-end */

/* doc-part: change */
/* Changes the language. The instances that play keep their line, and the
 * next play of each voice event uses the new language. */
static rkau_result set_language(rkau_context* context, language_files* files,
                                const char* language) {
    files->language = language;
    rkau_result first_error = RKAU_OK;
    for (size_t i = 0; i < files->voice_count; ++i) {
        /* A file that is missing in the new language keeps the old one: go
         * on with the other files. */
        const rkau_result result =
            rkau_file_changed(context, files->voice_paths[i], files->voice_path_lengths[i]);
        if (result != RKAU_OK && first_error == RKAU_OK) {
            first_error = result;
        }
    }
    return first_error;
}
/* doc-part-end */

static void on_diagnostic(void* user_data, const rkau_diagnostic* diagnostic) {
    int* problems = user_data;
    fprintf(stderr, "%.*s:%u:%u: %.*s\n", (int)diagnostic->file_length, diagnostic->file,
            diagnostic->line, diagnostic->column, (int)diagnostic->message_length,
            diagnostic->message);
    ++*problems;
}

/* Plays the event and renders its first second. */
static rkau_result play_line(rkau_context* context, rkau_event_id event) {
    float frames[2 * 800];
    rkau_result result = rkau_event_play(context, event, NULL);
    for (int frame = 0; frame < 60 && result == RKAU_OK; ++frame) {
        result = rkau_context_update(context, 1.0f / 60.0f);
        if (result == RKAU_OK) {
            result = rkau_context_render(context, frames, 800);
        }
    }
    return result;
}

int main(int argc, char** argv) {
    const char* folder = argc > 1 ? argv[1] : ".";
    rkau_desktop_files* desktop = NULL;
    if (rkau_desktop_files_create(folder, strlen(folder), &desktop) != RKAU_OK) {
        return 1;
    }

    /* doc-part: setup */
    static language_files files;
    rkau_desktop_files_get_interface(desktop, &files.inner);
    files.language = "en";

    rkau_context_desc desc;
    memset(&desc, 0, sizeof(desc));
    desc.struct_size = sizeof(desc);
    desc.version = RKAU_VERSION;
    desc.sample_rate = 48000;
    desc.channel_count = 2;
    desc.allocator.allocate = heap_allocate;
    desc.allocator.deallocate = heap_deallocate;
    desc.files.user_data = &files;
    desc.files.load = language_load;
    desc.files.release = language_release;
    /* doc-part-end */
    int problems = 0;
    desc.diagnostics.user_data = &problems;
    desc.diagnostics.report = on_diagnostic;

    rkau_context* context = NULL;
    rkau_event_id hello = 0;
    rkau_result result = rkau_context_create(&desc, &context);
    if (result == RKAU_OK) {
        result = rkau_event_file_load(context, "dialog.toml", 11);
    }
    if (result == RKAU_OK) {
        result = rkau_event_find(context, "hello", 5, &hello);
    }
    if (result == RKAU_OK) {
        result = play_line(context, hello);
    }
    if (result == RKAU_OK) {
        result = set_language(context, &files, "de");
    }
    if (result == RKAU_OK) {
        result = play_line(context, hello);
    }
    if (result == RKAU_OK) {
        /* The file of "hello" is missing in French: the change fails for
         * that file, with a warning, and "hello" keeps the German file. The
         * other files change. */
        const int problems_before = problems;
        if (set_language(context, &files, "fr") == RKAU_OK || problems != problems_before + 1) {
            fprintf(stderr, "the French change did not give one warning\n");
            result = RKAU_ERROR_INVALID_FILE;
        } else {
            printf("hello keeps the old language\n");
            problems = problems_before;
            result = play_line(context, hello);
        }
    }
    if (result != RKAU_OK) {
        fprintf(stderr, "a call failed with %d\n", (int)result);
    }
    rkau_context_destroy(context);
    rkau_desktop_files_destroy(desktop);
    return result == RKAU_OK && problems == 0 ? 0 : 1;
}
