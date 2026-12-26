/*
 * The Files tab of the sound test room (files_tab.h).
 */
#include "files_tab.h"

#include <stdio.h>
#include <string.h>

/* The fade of a stop, in seconds: a file by path has no fade_out. */
#define STOP_SECONDS 0.3f

static const struct {
    const char* name;
    rkau_load_mode mode;
} modes[FILES_MODES] = {{"stream", RKAU_LOAD_MODE_STREAM},
                        {"compressed", RKAU_LOAD_MODE_COMPRESSED},
                        {"decoded", RKAU_LOAD_MODE_DECODED}};

/* The longest time that the tab shows: 9999 minutes. */
#define MAX_SHOWN_SECONDS (9999.0 * 60.0)

/* Counts a failed call of the C API. */
static void check(files_tab* tab, rkau_result result, const char* what) {
    if (result != RKAU_OK) {
        ++tab->failures;
        tab->failed_call = what;
    }
}

/* Writes a time such as "1:05.3". The limit keeps the text in the buffer, also
 * for a file whose header gives a length that cannot be true. */
static void write_time(char* out, size_t capacity, double seconds) {
    const double shown = seconds < MAX_SHOWN_SECONDS ? seconds : MAX_SHOWN_SECONDS;
    const unsigned tenths = shown > 0.0 ? (unsigned)(shown * 10.0) : 0U;
    snprintf(out, capacity, "%u:%02u.%u", tenths / 600U, tenths / 10U % 60U, tenths % 10U);
}

static void show_time(files_tab* tab) {
    char length[24];
    write_time(tab->time_text, sizeof(tab->time_text), tab->position);
    write_time(length, sizeof(length), tab->length);
    tab->progress = 0.0;
    if (tab->length > 0.0) {
        const double part = tab->position / tab->length;
        tab->progress = part < 1.0 ? 100.0 * part : 100.0;
    }
    switch (tab->length_kind) {
    case RKAU_LENGTH_EXACT:
        snprintf(tab->length_text, sizeof(tab->length_text), "of %s (exact)", length);
        break;
    case RKAU_LENGTH_ESTIMATE:
        snprintf(tab->length_text, sizeof(tab->length_text), "of about %s (estimate)", length);
        break;
    default:
        snprintf(tab->length_text, sizeof(tab->length_text), "length not known");
        break;
    }
}

int files_tab_start(files_tab* tab, rkau_context* audio) {
    memset(tab, 0, sizeof(*tab));
    tab->audio = audio;
    files_tab_set_mode(tab, FILES_STREAM);
    files_tab_choose(tab, "sounds/calm_melody.ogg");
    return rkau_bus_find(audio, "music", 5, &tab->bus) == RKAU_OK;
}

size_t files_tab_name_start(const char* path, size_t length) {
    size_t start = length;
    while (start > 0 && path[start - 1] != '/' && path[start - 1] != '\\') {
        --start;
    }
    return start;
}

bool files_tab_choose(files_tab* tab, const char* path) {
    if (strlen(path) >= sizeof(tab->path)) {
        return false;
    }
    snprintf(tab->path, sizeof(tab->path), "%s", path);
    snprintf(tab->name, sizeof(tab->name), "%s", path + files_tab_name_start(path, strlen(path)));
    tab->position = 0.0;
    tab->length = 0.0;
    tab->length_kind = RKAU_LENGTH_UNKNOWN;
    show_time(tab);
    return true;
}

void files_tab_set_mode(files_tab* tab, files_mode mode) {
    snprintf(tab->mode, sizeof(tab->mode), "%s", modes[mode].name);
}

files_mode files_tab_find_mode(const char* name, size_t length) {
    int index = 0;
    while (index < FILES_MODES &&
           (strlen(modes[index].name) != length || memcmp(modes[index].name, name, length) != 0)) {
        ++index;
    }
    return (files_mode)index;
}

void files_tab_play(files_tab* tab) {
    rkau_file_play_desc play;
    rkau_result result;
    files_tab_stop(tab);
    memset(&play, 0, sizeof(play));
    play.struct_size = sizeof(play);
    play.path = tab->path;
    play.path_length = strlen(tab->path);
    play.load_mode = modes[files_tab_find_mode(tab->mode, strlen(tab->mode))].mode;
    play.bus = tab->bus;
    play.loop = tab->loop ? 1u : 0u;
    result = rkau_file_play(tab->audio, &play, &tab->instance);
    tab->playing = result == RKAU_OK;
    /* The player chose the file, so a bad one is no fault of the room. */
    if (result != RKAU_ERROR_FILE_READ && result != RKAU_ERROR_INVALID_FILE) {
        check(tab, result, "play a file by its path");
    }
}

void files_tab_stop(files_tab* tab) {
    if (tab->playing) {
        check(tab, rkau_instance_stop(tab->audio, tab->instance, STOP_SECONDS), "stop the file");
        tab->playing = false;
        tab->instance = 0;
    }
}

void files_tab_read(files_tab* tab) {
    if (tab->playing) {
        check(tab, rkau_instance_get_play_position(tab->audio, tab->instance, &tab->position),
              "read the position of the file");
        check(tab,
              rkau_instance_get_length(tab->audio, tab->instance, &tab->length, &tab->length_kind),
              "read the length of the file");
        show_time(tab);
    }
}

void files_tab_ended(files_tab* tab, rkau_instance instance) {
    if (tab->playing && tab->instance == instance) {
        tab->playing = false;
        tab->instance = 0;
        tab->position = tab->length;
        show_time(tab);
    }
}
