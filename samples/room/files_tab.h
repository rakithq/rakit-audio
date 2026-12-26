/*
 * The Files tab of the sound test room, with no SDL: it plays a sound file by
 * its path, with no event file, and shows its position and its length.
 *
 * It is a part of the room (room.h): room_start, room_do and room_update call
 * these functions.
 */
#ifndef RAKIT_AUDIO_SAMPLE_FILES_TAB_H
#define RAKIT_AUDIO_SAMPLE_FILES_TAB_H

#include "rakit_audio.h"

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The longest path of a file, with its zero. */
#define FILES_TAB_PATH_SIZE 1024

/* How the file is in memory, in the order of the buttons. */
typedef enum files_mode { FILES_STREAM, FILES_COMPRESSED, FILES_DECODED, FILES_MODES } files_mode;

typedef struct files_tab {
    /* The control that the UI writes: the next play repeats the file. */
    bool loop;

    /* The values that the UI shows. */
    bool playing;
    char mode[12];
    /* The name of the file, with no folder. */
    char name[96];
    char time_text[32];
    char length_text[48];
    /* The position in percent of the length, or 0 when it is not known. */
    double progress;

    /* The position and the length at the last update, in seconds. */
    double position;
    double length;
    rkau_length_kind length_kind;

    /* Failed calls of the C API, and the name of the last one. */
    int failures;
    const char* failed_call;

    /* The rest is the state of the tab. */
    rkau_context* audio;
    rkau_bus_id bus;
    rkau_instance instance;
    char path[FILES_TAB_PATH_SIZE];
} files_tab;

/* Sets the controls to their start values, with a file of the room. Gives 0 on
 * failure. */
int files_tab_start(files_tab* tab, rkau_context* audio);

/* Takes another file for the next play. Gives false for a path that is too
 * long. */
bool files_tab_choose(files_tab* tab, const char* path);

/* Gives the place of the file name in the path of `length` bytes, after the
 * last folder. */
size_t files_tab_name_start(const char* path, size_t length);

void files_tab_set_mode(files_tab* tab, files_mode mode);

/* Finds the load mode `name` of `length` bytes. Gives FILES_MODES for no
 * mode. */
files_mode files_tab_find_mode(const char* name, size_t length);

/* Plays the file from its start. The one that plays stops. The diagnostics
 * callback of the context tells why a file cannot play. */
void files_tab_play(files_tab* tab);

/* Fades the file out. */
void files_tab_stop(files_tab* tab);

/* Reads the position and the length. Call it after rkau_context_update. */
void files_tab_read(files_tab* tab);

/* Tells that `instance` ended (RKAU_NOTIFICATION_ENDED). */
void files_tab_ended(files_tab* tab, rkau_instance instance);

#ifdef __cplusplus
}
#endif

#endif /* RAKIT_AUDIO_SAMPLE_FILES_TAB_H */
