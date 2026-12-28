/*
 * The game side of the sound test room, with no SDL: the state of the tour,
 * the actions of the controls, the logic of each frame, the notifications
 * of the audio context and the values that the UI shows.
 *
 * main.c has the window, the audio device, the files and the frame loop. It
 * makes the audio context with room_notify as its notification callback,
 * loads events.toml and mix.toml, and then calls room_start, room_attach_ui
 * and room_update in each frame.
 */
#ifndef RAKIT_AUDIO_SAMPLE_ROOM_H
#define RAKIT_AUDIO_SAMPLE_ROOM_H

#include "files_tab.h"
#include "music_tab.h"
#include "rakit_audio.h"
#include "rakit_ui.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The rows of the voice list in the debug panel, at most. */
#define ROOM_VOICE_ROWS 10
/* The regions of sounds/dialog.wav: one subtitle each. */
#define ROOM_DIALOG_REGIONS 6
/* The files and UI sounds that can have a problem in the hot reload panel at
 * one time. */
#define ROOM_PROBLEM_FILES 8
/* The name of the UI files in the hot reload panel: they load again
 * together. */
#define ROOM_UI_FILES "room.html or room.css"
/* The name of the press sound of the card and of the tap button in room.css. A
 * button calls its function when it goes up, which is too late for a beat, but
 * its press sound comes when it goes down. */
#define ROOM_BEAT_PRESS "beat_press"
/* The buses that the debug panel shows with a level meter. */
#define ROOM_METERS 9

/* The size of the top view in the 3D panel, in CSS px, and the distance
 * from its middle to its edge, in meters. room.css has the same size. */
#define ROOM_VIEW_PX 168.0
#define ROOM_VIEW_METERS 48.0

/* The buses with a range in the Volume panel. */
#define ROOM_VOLUMES 3

/* What a control or a key does. */
typedef enum room_action {
    ROOM_TOGGLE_MUSIC,
    ROOM_TOGGLE_PAUSE,
    ROOM_SURFACE_STONE,
    ROOM_SURFACE_GRASS,
    ROOM_TOGGLE_WALK,
    ROOM_WALK_SLOWER,
    ROOM_WALK_FASTER,
    ROOM_TOGGLE_MOVE,
    ROOM_FLY_SLOWER,
    ROOM_FLY_FASTER,
    ROOM_PATH_SMALLER,
    ROOM_PATH_LARGER,
    ROOM_TOGGLE_HALL,
    ROOM_TOGGLE_MONO,
    ROOM_PLAY_LINE,
    ROOM_SWITCH_TAB,
    ROOM_SHOW_SOUNDS,
    ROOM_SHOW_MUSIC,
    ROOM_SHOW_FILES,
    /* In the order of music_section. */
    ROOM_MUSIC_CALM,
    ROOM_MUSIC_BATTLE,
    ROOM_MUSIC_VICTORY,
    ROOM_MUSIC_STOP,
    ROOM_LESS_INTENSITY,
    ROOM_MORE_INTENSITY,
    /* Plays the card, or taps the beat of the calibration, at the time in
     * press_time. */
    ROOM_PRESS_BEAT,
    ROOM_TOGGLE_CALIBRATION,
    ROOM_RESET_CORRECTION,
    /* Plays or stops the file of the Files tab. */
    ROOM_TOGGLE_FILE,
    ROOM_TOGGLE_FILE_LOOP,
    /* In the order of files_mode. */
    ROOM_FILE_STREAM,
    ROOM_FILE_COMPRESSED,
    ROOM_FILE_DECODED
} room_action;

/* A row of the voice list: one live instance. */
typedef struct room_voice_row {
    char event[24];
    char bus[16];
    char state[12];
    int32_t priority;
    char loudness[16];
    char distance[16];
} room_voice_row;

/* The last problem of a file (or of a group of files that load together),
 * until the file loads again with no problem. */
typedef struct room_problem {
    char source[FILES_TAB_PATH_SIZE];
    char text[320];
    bool used;
    /* The problem came in this frame, before the call of room_show_reload
     * for its file: that reload does not clear it. */
    bool fresh;
} room_problem;

/* A level meter of a bus: the widths of the bars in percent of the meter
 * (-60 dB to 0 dB), and the peak as text. */
typedef struct room_meter {
    char name[12];
    double peak;
    double rms;
    char text[16];
} room_meter;

/* The player volume of a bus: the position of its range in percent, and the
 * position that the sound has now. */
typedef struct room_volume {
    rkau_bus_id bus;
    double position;
    double applied;
} room_volume;

typedef struct room_state {
    /* The controls. The UI writes them (checkboxes and ranges), and the
     * actions change them. room_update applies them to the sound. */
    bool music_on;
    bool paused;
    bool walking;
    bool moving;
    bool hall;
    bool mono;
    char surface[8];
    /* 0 is a walk, 1 a run. */
    double walk_speed;
    /* The 3D source: its speed in m/s and the size of its path in meters. */
    double fly_speed;
    double path_size;
    /* The ranges of the Volume panel: music, game and ui. */
    room_volume volumes[ROOM_VOLUMES];
    /* The page has three tabs: the sounds, the interactive music, and a file by
     * its path. At most one of the two is true. */
    bool music_page;
    bool files_page;
    music_tab tab;
    files_tab files;
    /* The time of the input event that the host gives to the room or to the
     * UI now, on the clock of the audio context. The host sets it before each
     * press: a press on the beat counts at this time. */
    uint64_t press_time;

    /* The values that the UI shows. */
    char subtitle[160];
    char reload_status[160];
    char problem[320];
    /* The place of the source in the top view, in CSS px. */
    double dot_x;
    double dot_y;
    char source_text[64];
    char render_text[96];
    char pool_text[128];
    char memory_text[96];
    char counter_text[96];
    room_voice_row voices[ROOM_VOICE_ROWS];
    uint32_t voice_rows;
    int32_t live_instances;
    room_meter meters[ROOM_METERS];

    /* Failed calls of the C API, and errors or warnings of the files. */
    int failures;
    int file_problems;
    /* The subtitles that showed since the start. */
    int subtitles_shown;
    /* The names of the UI sounds that played, with a space between two, until
     * the buffer is full. The tour of --auto clears it before each input. */
    char ui_sounds[64];
    room_problem problems[ROOM_PROBLEM_FILES];
    /* Writes a line to the log of the program; NULL for no log. */
    void (*log)(void* user_data, const char* text);
    void* log_user_data;
    /* The clock of the audio context (rkau_context_desc.clock). */
    rkau_clock clock;

    /* The rest is the state of the room. */
    rkau_context* audio;
    rkui_context* ui;
    rkau_event_id music_event;
    rkau_event_id step_event;
    rkau_event_id drone_event;
    rkau_event_id line_event;
    rkau_param_id surface_param;
    rkau_param_id speed_param;
    float stone_value;
    float grass_value;
    rkau_bus_id game_bus;
    rkau_bus_id dialog_bus;
    rkau_bus_id meter_buses[ROOM_METERS];
    rkau_snapshot_id pause_snapshot;
    rkau_snapshot_id hall_snapshot;
    rkau_instance music;
    /* Where the music stopped, in seconds: it goes on from there. */
    double music_position;
    /* The music loop plays again after the calibration. */
    bool music_after;
    rkau_instance drone;
    rkau_instance line;
    /* The control values that the sound has now. */
    bool music_applied;
    bool game_waits_applied;
    bool dialog_waits_applied;
    bool paused_applied;
    bool moving_applied;
    bool hall_applied;
    bool mono_applied;
    /* The time to the next step, the angle of the source on its path, and
     * the time to the next read of the debug data, in seconds. */
    double step_wait;
    double angle;
    double debug_wait;
    /* The id of the marker region whose subtitle shows, or 0. */
    uint32_t subtitle_marker;
} room_state;

/* Sets the controls to their start values and finds the events, parameters,
 * buses and snapshots of events.toml and mix.toml, which `audio` has loaded.
 * Zero the room and set its log function and its clock first: the room can
 * show the problems of the first loads. Gives 0 on failure. */
int room_start(room_state* room, rkau_context* audio);

/* Registers the functions of room.html, makes the "room" model and binds
 * the values of `room` to it. Gives 0 on failure. */
int room_attach_ui(room_state* room, rkui_context* ui);

/* Does an action of a control or a key. */
void room_do(room_state* room, room_action action);

/* Shows the Files tab and plays the file at `path` there, for example one that
 * the player dropped on the window. */
void room_play_file(room_state* room, const char* path);

/* Runs the logic of a frame of `delta_time` seconds: applies the controls,
 * plays the steps, moves the source, calls rkau_context_update and reads the
 * debug data 10 times in a second. */
void room_update(room_state* room, float delta_time);

/* The notification callback of the audio context (rkau_context_desc): the
 * user data is the room. */
void room_notify(void* user_data, const rkau_notification* notification);

/* The sound callback of the UI context (rkui_context_desc.sounds): plays the
 * event of events.toml whose name is the name of the sound in room.css. The
 * name ROOM_BEAT_PRESS plays no event: it is a press on the beat. The user
 * data is the room. A name with no event shows a problem in the hot
 * reload panel, until events.toml or the UI files load again. */
void room_play_ui_sound(void* user_data, const rkui_sound* sound);

/* Shows a warning or an error of a file in the hot reload panel. `source`
 * names the file, or the group of files, that loads again to fix it: the
 * same text that room_show_reload gets. The panel keeps the problem until
 * `source` loads again with no problem. */
void room_show_problem(room_state* room, const char* source, size_t source_length,
                       const rkau_diagnostic* diagnostic);

/* Shows the result of a reload of `source` in the hot reload panel. A load
 * with no new problem clears the problems of `source`, and the warnings that
 * name `source` as a sound file. */
void room_show_reload(room_state* room, const char* source, size_t source_length, int loaded);

#ifdef __cplusplus
}
#endif

#endif /* RAKIT_AUDIO_SAMPLE_ROOM_H */
