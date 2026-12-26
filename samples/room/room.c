/*
 * The game side of the sound test room (room.h).
 */
#include "room.h"

#include "rakit_audio_debug.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* The time between two steps, in seconds: a walk and a run. */
#define STEP_WALK_SECONDS 0.62
#define STEP_RUN_SECONDS 0.30
/* The limits and the step of the ranges, as in room.html. */
#define FLY_SPEED_MIN 4.0
#define FLY_SPEED_MAX 60.0
#define PATH_SIZE_MIN 6.0
#define PATH_SIZE_MAX 30.0
/* The time between two reads of the debug data, in seconds. */
#define DEBUG_INTERVAL 0.1
/* The dB value of an empty meter. */
#define METER_FLOOR_DB (-60.0)

static const double pi = 3.14159265358979323846;

static const char* const meter_bus_names[ROOM_METERS] = {
    "master", "music", "game", "steps", "world", "dialog", "hall", "cards", "ui"};

/* The buses of the Volume panel and the names of their values in room.html. */
static const struct {
    const char* bus;
    const char* value;
} volume_names[ROOM_VOLUMES] = {
    {"music", "music_volume"}, {"game", "game_volume"}, {"ui", "ui_volume"}};

static void write_log(room_state* room, const char* text) {
    if (room->log != NULL) {
        room->log(room->log_user_data, text);
    }
}

/* Counts and logs a failed call of the C API. */
static void check(room_state* room, rkau_result result, const char* what) {
    char text[96];
    if (result == RKAU_OK) {
        return;
    }
    ++room->failures;
    snprintf(text, sizeof(text), "%s failed: result %d", what, (int)result);
    write_log(room, text);
}

/* Copies text of `length` bytes into `out`, cut to fit, with a zero. */
static void copy_text(char* out, size_t capacity, const char* text, size_t length) {
    if (length >= capacity) {
        length = capacity - 1;
    }
    memcpy(out, text, length);
    out[length] = '\0';
}

/* Tells if `text` of `length` bytes is `expected`. */
static bool is_text(const char* text, size_t length, const char* expected) {
    return strlen(expected) == length && memcmp(text, expected, length) == 0;
}

static double clamp(double value, double low, double high) {
    return value < low ? low : (value > high ? high : value);
}

/* ---- The problems of the files ---- */

/* The row of `source`, or a free row, or NULL when all rows have problems of
 * other files. */
static room_problem* find_problem(room_state* room, const char* source, size_t source_length) {
    room_problem* free_row = NULL;
    size_t index;
    for (index = 0; index < ROOM_PROBLEM_FILES; ++index) {
        room_problem* slot = &room->problems[index];
        if (!slot->used) {
            free_row = free_row == NULL ? slot : free_row;
        } else if (is_text(source, source_length, slot->source)) {
            return slot;
        }
    }
    return free_row;
}

/* Puts the first problem in the panel, with the number of the others. */
static void show_problems(room_state* room) {
    const room_problem* first = NULL;
    int others = 0;
    size_t index;
    for (index = 0; index < ROOM_PROBLEM_FILES; ++index) {
        if (room->problems[index].used) {
            if (first == NULL) {
                first = &room->problems[index];
            } else {
                ++others;
            }
        }
    }
    if (first == NULL) {
        copy_text(room->problem, sizeof(room->problem), "No problems", 11);
    } else if (others == 0) {
        copy_text(room->problem, sizeof(room->problem), first->text, strlen(first->text));
    } else {
        /* The text of the first problem gives room to the count. */
        snprintf(room->problem, sizeof(room->problem), "%.280s (and %d more %s)", first->text,
                 others, others == 1 ? "problem" : "problems");
    }
}

/* Keeps `text` as the problem of `source` and shows it. */
static void keep_problem(room_state* room, const char* source, size_t source_length,
                         const char* text) {
    room_problem* slot = find_problem(room, source, source_length);
    if (slot == NULL) {
        /* All rows have problems: the last one gives its place. */
        slot = &room->problems[ROOM_PROBLEM_FILES - 1];
    }
    copy_text(slot->source, sizeof(slot->source), source, source_length);
    copy_text(slot->text, sizeof(slot->text), text, strlen(text));
    slot->used = true;
    slot->fresh = true;
    show_problems(room);
}

/* Takes the problem of `source` out of the panel. */
static void clear_problem(room_state* room, const char* source, size_t source_length) {
    room_problem* slot = find_problem(room, source, source_length);
    if (slot != NULL && slot->used) {
        slot->used = false;
        show_problems(room);
    }
}

/* The problem of the music: the stream stopped before the music ended. */
static const char music_source[] = "music";
/* The start of the source of a UI sound problem: room.css names an event that
 * events.toml does not have. The name of the sound follows it, so each name
 * has its own row. */
static const char ui_sound_source[] = "UI sound ";

/* ---- Start ---- */

static int find_event(room_state* room, const char* name, rkau_event_id* out_event) {
    if (rkau_event_find(room->audio, name, strlen(name), out_event) != RKAU_OK) {
        char text[96];
        snprintf(text, sizeof(text), "events.toml has no event \"%s\"", name);
        write_log(room, text);
        return 0;
    }
    return 1;
}

static int find_bus(room_state* room, const char* name, rkau_bus_id* out_bus) {
    if (rkau_bus_find(room->audio, name, strlen(name), out_bus) != RKAU_OK) {
        char text[96];
        snprintf(text, sizeof(text), "mix.toml has no bus \"%s\"", name);
        write_log(room, text);
        return 0;
    }
    return 1;
}

static int find_snapshot(room_state* room, const char* name, rkau_snapshot_id* out_snapshot) {
    if (rkau_snapshot_find(room->audio, name, strlen(name), out_snapshot) != RKAU_OK) {
        char text[96];
        snprintf(text, sizeof(text), "mix.toml has no snapshot \"%s\"", name);
        write_log(room, text);
        return 0;
    }
    return 1;
}

/* Finds the number of a value of the named parameter "surface". */
static int find_surface(room_state* room, const char* name, float* out_value) {
    uint32_t value = 0;
    if (rkau_param_find_value(room->audio, room->surface_param, name, strlen(name), &value) !=
        RKAU_OK) {
        char text[96];
        snprintf(text, sizeof(text), "the parameter \"surface\" has no value \"%s\"", name);
        write_log(room, text);
        return 0;
    }
    *out_value = (float)value;
    return 1;
}

int room_start(room_state* room, rkau_context* audio) {
    size_t index;
    int ok;
    room->audio = audio;
    copy_text(room->surface, sizeof(room->surface), "stone", 5);
    room->walk_speed = 0.3;
    room->fly_speed = 16.0;
    room->path_size = 18.0;
    copy_text(room->reload_status, sizeof(room->reload_status), "Watching the files", 18);
    show_problems(room);

    ok = find_event(room, "music", &room->music_event) &&
         find_event(room, "step", &room->step_event) &&
         find_event(room, "drone", &room->drone_event) &&
         find_event(room, "line", &room->line_event);
    ok = ok && rkau_param_find(audio, "surface", 7, &room->surface_param) == RKAU_OK &&
         rkau_param_find(audio, "speed", 5, &room->speed_param) == RKAU_OK &&
         find_surface(room, "stone", &room->stone_value) &&
         find_surface(room, "grass", &room->grass_value);
    ok = ok && find_bus(room, "game", &room->game_bus) &&
         find_bus(room, "dialog", &room->dialog_bus) &&
         find_snapshot(room, "pause", &room->pause_snapshot) &&
         find_snapshot(room, "hall", &room->hall_snapshot);
    if (ok && !music_tab_start(&room->tab, audio)) {
        write_log(room, "events.toml does not have all of the music and the card sounds");
        ok = 0;
    }
    if (ok && !files_tab_start(&room->files, audio)) {
        write_log(room, "mix.toml has no bus \"music\"");
        ok = 0;
    }
    if (ok) {
        /* The listener stands at 0,0,0 and looks to -Z, with +Y up: the top
         * view of room.html shows -Z up and +X right. */
        rkau_listener listener;
        memset(&listener, 0, sizeof(listener));
        listener.struct_size = sizeof(listener);
        listener.forward.z = -1.0f;
        listener.up.y = 1.0f;
        check(room, rkau_listener_set(audio, &listener), "set the listener");
    }
    for (index = 0; ok && index < ROOM_METERS; ++index) {
        ok = find_bus(room, meter_bus_names[index], &room->meter_buses[index]);
        copy_text(room->meters[index].name, sizeof(room->meters[index].name),
                  meter_bus_names[index], strlen(meter_bus_names[index]));
    }
    for (index = 0; ok && index < ROOM_VOLUMES; ++index) {
        /* The start volume of a bus is the one of the mix. */
        ok = find_bus(room, volume_names[index].bus, &room->volumes[index].bus);
        room->volumes[index].position = 100.0;
        room->volumes[index].applied = 100.0;
    }
    return ok;
}

/* ---- Actions ---- */

/* The functions that room.html calls. Each one does the action in its user
 * data; set_surface takes the name of the surface. */
static void do_action(room_state* room, room_action action) {
    room_do(room, action);
}

static void toggle_music(void* user_data, const rkui_call* call) {
    (void)call;
    do_action((room_state*)user_data, ROOM_TOGGLE_MUSIC);
}

static void play_line(void* user_data, const rkui_call* call) {
    (void)call;
    do_action((room_state*)user_data, ROOM_PLAY_LINE);
}

static void show_tab(void* user_data, const rkui_call* call) {
    if (call->argument_count == 1 && call->arguments[0].type == RKUI_VALUE_STRING) {
        const char* name = call->arguments[0].string;
        const size_t length = call->arguments[0].string_length;
        const room_action other =
            is_text(name, length, "files") ? ROOM_SHOW_FILES : ROOM_SHOW_SOUNDS;
        do_action((room_state*)user_data, is_text(name, length, "music") ? ROOM_SHOW_MUSIC : other);
    }
}

static void toggle_file(void* user_data, const rkui_call* call) {
    (void)call;
    do_action((room_state*)user_data, ROOM_TOGGLE_FILE);
}

static void set_file_mode(void* user_data, const rkui_call* call) {
    if (call->argument_count == 1 && call->arguments[0].type == RKUI_VALUE_STRING) {
        const files_mode mode =
            files_tab_find_mode(call->arguments[0].string, call->arguments[0].string_length);
        if (mode != FILES_MODES) {
            do_action((room_state*)user_data, (room_action)(ROOM_FILE_STREAM + (int)mode));
        }
    }
}

static void play_section(void* user_data, const rkui_call* call) {
    if (call->argument_count == 1 && call->arguments[0].type == RKUI_VALUE_STRING) {
        const music_section section =
            music_tab_find_section(call->arguments[0].string, call->arguments[0].string_length);
        if (section != MUSIC_SECTIONS) {
            do_action((room_state*)user_data, (room_action)(ROOM_MUSIC_CALM + (int)section));
        }
    }
}

static void stop_section(void* user_data, const rkui_call* call) {
    (void)call;
    do_action((room_state*)user_data, ROOM_MUSIC_STOP);
}

static void toggle_calibration(void* user_data, const rkui_call* call) {
    (void)call;
    do_action((room_state*)user_data, ROOM_TOGGLE_CALIBRATION);
}

static void reset_correction(void* user_data, const rkui_call* call) {
    (void)call;
    do_action((room_state*)user_data, ROOM_RESET_CORRECTION);
}

static void set_surface(void* user_data, const rkui_call* call) {
    room_state* room = user_data;
    if (call->argument_count != 1 || call->arguments[0].type != RKUI_VALUE_STRING) {
        return;
    }
    if (call->arguments[0].string_length == 5 &&
        memcmp(call->arguments[0].string, "grass", 5) == 0) {
        room_do(room, ROOM_SURFACE_GRASS);
    } else {
        room_do(room, ROOM_SURFACE_STONE);
    }
}

/* Plays a section of the interactive music. The music loop of the Sounds tab
 * and the file of the Files tab stop: they would play over each other. */
static void play_interactive_music(room_state* room, music_section section) {
    room->music_on = false;
    files_tab_stop(&room->files);
    music_tab_play(&room->tab, section);
}

/* Plays the file of the Files tab in place of the other music. */
static void play_file(room_state* room) {
    room->music_on = false;
    music_tab_stop(&room->tab);
    clear_problem(room, room->files.path, strlen(room->files.path));
    files_tab_play(&room->files);
    write_log(room, room->files.playing ? "file: on" : "file: cannot play");
}

static void show_page(room_state* room, bool music, bool files) {
    room->music_page = music;
    room->files_page = files;
}

/* Opens or closes the calibration. The music loop is silent while it is
 * open, so that the player hears only the metronome. */
static void toggle_calibration_screen(room_state* room) {
    if (room->tab.calibrating) {
        music_tab_close_calibration(&room->tab);
        room->music_on = room->music_after;
    } else {
        room->music_after = room->music_on;
        room->music_on = false;
        files_tab_stop(&room->files);
        show_page(room, true, false);
        music_tab_open_calibration(&room->tab);
    }
}

void room_do(room_state* room, room_action action) {
    /* The calibration is over the page: the other controls wait. */
    if (room->tab.calibrating && action != ROOM_PRESS_BEAT && action != ROOM_TOGGLE_CALIBRATION &&
        action != ROOM_RESET_CORRECTION) {
        return;
    }
    switch (action) {
    case ROOM_TOGGLE_MUSIC:
        room->music_on = !room->music_on;
        if (room->music_on) {
            music_tab_stop(&room->tab);
            files_tab_stop(&room->files);
        }
        break;
    case ROOM_TOGGLE_PAUSE:
        room->paused = !room->paused;
        break;
    case ROOM_SURFACE_STONE:
        copy_text(room->surface, sizeof(room->surface), "stone", 5);
        break;
    case ROOM_SURFACE_GRASS:
        copy_text(room->surface, sizeof(room->surface), "grass", 5);
        break;
    case ROOM_TOGGLE_WALK:
        room->walking = !room->walking;
        break;
    case ROOM_WALK_SLOWER:
        room->walk_speed = clamp(room->walk_speed - 0.1, 0.0, 1.0);
        break;
    case ROOM_WALK_FASTER:
        room->walk_speed = clamp(room->walk_speed + 0.1, 0.0, 1.0);
        break;
    case ROOM_TOGGLE_MOVE:
        room->moving = !room->moving;
        break;
    case ROOM_FLY_SLOWER:
        room->fly_speed = clamp(room->fly_speed - 4.0, FLY_SPEED_MIN, FLY_SPEED_MAX);
        break;
    case ROOM_FLY_FASTER:
        room->fly_speed = clamp(room->fly_speed + 4.0, FLY_SPEED_MIN, FLY_SPEED_MAX);
        break;
    case ROOM_PATH_SMALLER:
        room->path_size = clamp(room->path_size - 2.0, PATH_SIZE_MIN, PATH_SIZE_MAX);
        break;
    case ROOM_PATH_LARGER:
        room->path_size = clamp(room->path_size + 2.0, PATH_SIZE_MIN, PATH_SIZE_MAX);
        break;
    case ROOM_TOGGLE_HALL:
        room->hall = !room->hall;
        break;
    case ROOM_TOGGLE_MONO:
        room->mono = !room->mono;
        break;
    case ROOM_PLAY_LINE: {
        /* One line at a time (max_instances = 1 in events.toml): a play while
         * it plays does not start. */
        rkau_instance_state state = RKAU_INSTANCE_STATE_ENDED;
        if (room->line != 0 &&
            rkau_instance_get_state(room->audio, room->line, &state) == RKAU_OK &&
            state != RKAU_INSTANCE_STATE_ENDED) {
            break;
        }
        check(room, rkau_event_play(room->audio, room->line_event, &room->line), "play line");
        write_log(room, "dialog: play the line");
        break;
    }
    case ROOM_SWITCH_TAB:
        /* From the sounds to the music, then to the files. */
        show_page(room, !room->music_page && !room->files_page, room->music_page);
        break;
    case ROOM_SHOW_SOUNDS:
        show_page(room, false, false);
        break;
    case ROOM_SHOW_MUSIC:
        show_page(room, true, false);
        break;
    case ROOM_SHOW_FILES:
        show_page(room, false, true);
        break;
    case ROOM_MUSIC_CALM:
    case ROOM_MUSIC_BATTLE:
    case ROOM_MUSIC_VICTORY:
        play_interactive_music(room, (music_section)(action - ROOM_MUSIC_CALM));
        break;
    case ROOM_MUSIC_STOP:
        music_tab_stop(&room->tab);
        break;
    case ROOM_LESS_INTENSITY:
        music_tab_move_intensity(&room->tab, -10.0);
        break;
    case ROOM_MORE_INTENSITY:
        music_tab_move_intensity(&room->tab, 10.0);
        break;
    case ROOM_PRESS_BEAT:
        music_tab_press(&room->tab, room->press_time);
        break;
    case ROOM_TOGGLE_CALIBRATION:
        toggle_calibration_screen(room);
        break;
    case ROOM_RESET_CORRECTION:
        music_tab_reset_correction(&room->tab);
        break;
    case ROOM_TOGGLE_FILE:
        if (room->files.playing) {
            files_tab_stop(&room->files);
        } else {
            play_file(room);
        }
        break;
    case ROOM_TOGGLE_FILE_LOOP:
        room->files.loop = !room->files.loop;
        break;
    case ROOM_FILE_STREAM:
    case ROOM_FILE_COMPRESSED:
    case ROOM_FILE_DECODED:
        files_tab_set_mode(&room->files, (files_mode)(action - ROOM_FILE_STREAM));
        break;
    }
}

void room_play_file(room_state* room, const char* path) {
    /* The calibration is over the page. */
    if (room->tab.calibrating) {
        return;
    }
    files_tab_stop(&room->files);
    show_page(room, false, true);
    if (files_tab_choose(&room->files, path)) {
        play_file(room);
    } else {
        write_log(room, "file: the path is too long");
    }
}

/* ---- Frame logic ---- */

/* Gives a bus the player volume of its range when the range moved. */
static void apply_volume(room_state* room, room_volume* volume) {
    const double position = clamp(volume->position / 100.0, 0.0, 1.0);
    if (volume->position == volume->applied) {
        return;
    }
    volume->applied = volume->position;
    /* The square makes the steps of the range sound more even: the middle is
     * 12 dB quieter. */
    check(room, rkau_bus_set_volume(room->audio, volume->bus, (float)(position * position)),
          "set a player volume");
}

/* The game waits in a pause, and while the calibration is open: the player must
 * hear the metronome well. */
static bool game_waits(const room_state* room) {
    return room->paused || room->tab.calibrating;
}

/* Plays or stops the music, sets the volumes, pauses the game and turns the
 * snapshots and the mono output on or off when a control changed. */
static void apply_controls(room_state* room) {
    size_t index;
    for (index = 0; index < ROOM_VOLUMES; ++index) {
        apply_volume(room, &room->volumes[index]);
    }
    if (room->music_on != room->music_applied) {
        room->music_applied = room->music_on;
        if (room->music_on) {
            clear_problem(room, music_source, sizeof(music_source) - 1);
            check(room,
                  rkau_event_play_at(room->audio, room->music_event, room->music_position,
                                     &room->music),
                  "play music");
        } else {
            /* The next start goes on from here. An instance that ended has no
             * position, so read it before the stop. */
            rkau_result result =
                rkau_instance_get_play_position(room->audio, room->music, &room->music_position);
            if (result != RKAU_ERROR_STALE_HANDLE) {
                check(room, result, "read the music position");
            }
            /* The fade_out of the event. A stale handle (the music ended) is
             * no fault. */
            result = rkau_instance_stop(room->audio, room->music, RKAU_FADE_EVENT);
            if (result != RKAU_ERROR_STALE_HANDLE) {
                check(room, result, "stop music");
            }
            room->music = 0;
        }
        write_log(room, room->music_on ? "music: on" : "music: off");
    }
    if (game_waits(room) != room->game_waits_applied) {
        room->game_waits_applied = game_waits(room);
        check(room,
              rkau_bus_set_paused(room->audio, room->game_bus, room->game_waits_applied ? 1u : 0u),
              "pause the game bus");
    }
    if (room->tab.calibrating != room->dialog_waits_applied) {
        room->dialog_waits_applied = room->tab.calibrating;
        check(room,
              rkau_bus_set_paused(room->audio, room->dialog_bus, room->tab.calibrating ? 1u : 0u),
              "pause the dialog bus");
    }
    if (room->paused != room->paused_applied) {
        room->paused_applied = room->paused;
        check(room,
              rkau_snapshot_set_active(room->audio, room->pause_snapshot, room->paused ? 1u : 0u),
              "pause snapshot");
        write_log(room, room->paused ? "game: paused" : "game: resumed");
    }
    if (room->hall != room->hall_applied) {
        room->hall_applied = room->hall;
        check(room,
              rkau_snapshot_set_active(room->audio, room->hall_snapshot, room->hall ? 1u : 0u),
              "hall snapshot");
        write_log(room, room->hall ? "hall: on" : "hall: off");
    }
    if (room->mono != room->mono_applied) {
        room->mono_applied = room->mono;
        check(room, rkau_context_set_mono(room->audio, room->mono ? 1u : 0u), "mono output");
        write_log(room, room->mono ? "mono: on" : "mono: off");
    }
}

/* Plays a step when it is time. The game sets the surface and the speed of
 * the next play, then plays the step. */
static void walk(room_state* room, double delta_time) {
    const double interval =
        STEP_WALK_SECONDS + (STEP_RUN_SECONDS - STEP_WALK_SECONDS) * room->walk_speed;
    if (!room->walking) {
        room->step_wait = 0.0;
        return;
    }
    room->step_wait -= delta_time;
    if (room->step_wait > 0.0) {
        return;
    }
    room->step_wait += interval;
    if (room->step_wait < 0.0) {
        /* After a long frame: one step now, the next one after the interval. */
        room->step_wait = interval;
    }
    check(room,
          rkau_event_set_param(room->audio, room->step_event, room->surface_param,
                               strcmp(room->surface, "grass") == 0 ? room->grass_value
                                                                   : room->stone_value),
          "set the surface");
    check(room,
          rkau_event_set_param(room->audio, room->step_event, room->speed_param,
                               (float)clamp(room->walk_speed, 0.0, 1.0)),
          "set the speed");
    check(room, rkau_event_play(room->audio, room->step_event, NULL), "play a step");
}

/* The place and the velocity of the source on its path: a circle of radius
 * `size`, whose middle is size/2 in front of the listener. So the distance
 * changes from size/2 to 1.5 size, and the source comes nearer and goes
 * away: the Doppler pitch changes. */
static void path_point(const room_state* room, rkau_instance_position* out) {
    const double size = clamp(room->path_size, PATH_SIZE_MIN, PATH_SIZE_MAX);
    const double speed = clamp(room->fly_speed, FLY_SPEED_MIN, FLY_SPEED_MAX);
    memset(out, 0, sizeof(*out));
    out->struct_size = sizeof(*out);
    out->position.x = (float)(size * sin(room->angle));
    out->position.z = (float)(-0.5 * size + size * cos(room->angle));
    out->velocity.x = (float)(speed * cos(room->angle));
    out->velocity.z = (float)(-speed * sin(room->angle));
}

/* Moves the source along its path, and plays or stops it when "Move"
 * changed. */
static void fly(room_state* room, double delta_time) {
    rkau_instance_position place;
    rkau_result result;
    double distance;
    if (room->moving != room->moving_applied) {
        room->moving_applied = room->moving;
        if (room->moving) {
            path_point(room, &place);
            check(room, rkau_event_play(room->audio, room->drone_event, &room->drone),
                  "play the drone");
            /* Before the start, the place applies at once. */
            check(room, rkau_instance_set_position(room->audio, room->drone, &place),
                  "place the drone");
        } else {
            result = rkau_instance_stop(room->audio, room->drone, RKAU_FADE_EVENT);
            if (result != RKAU_ERROR_STALE_HANDLE) {
                check(room, result, "stop the drone");
            }
            room->drone = 0;
        }
    }
    if (room->moving) {
        const double size = clamp(room->path_size, PATH_SIZE_MIN, PATH_SIZE_MAX);
        room->angle += delta_time * clamp(room->fly_speed, FLY_SPEED_MIN, FLY_SPEED_MAX) / size;
        room->angle = fmod(room->angle, 2.0 * pi);
        path_point(room, &place);
        result = rkau_instance_set_position(room->audio, room->drone, &place);
        if (result == RKAU_ERROR_STALE_HANDLE) {
            /* The drone ended, for example when a saved events.toml had no
             * drone for a moment: it plays again at the next frame. */
            room->moving_applied = false;
        } else {
            check(room, result, "move the drone");
        }
    }
    path_point(room, &place);
    distance = sqrt((double)place.position.x * (double)place.position.x +
                    (double)place.position.z * (double)place.position.z);
    /* The top view: right is +X and up is -Z (forward of the listener). The
     * dot is 12 px wide. */
    room->dot_x = ROOM_VIEW_PX / 2.0 +
                  (double)place.position.x * ROOM_VIEW_PX / (2.0 * ROOM_VIEW_METERS) - 6.0;
    room->dot_y = ROOM_VIEW_PX / 2.0 +
                  (double)place.position.z * ROOM_VIEW_PX / (2.0 * ROOM_VIEW_METERS) - 6.0;
    snprintf(room->source_text, sizeof(room->source_text), "%s, %.0f m away",
             room->moving ? "flying" : "still", distance);
}

/* ---- Debug data ---- */

static const char* state_name(rkau_instance_state state) {
    switch (state) {
    case RKAU_INSTANCE_STATE_PLAYING:
        return "playing";
    case RKAU_INSTANCE_STATE_VIRTUAL:
        return "virtual";
    case RKAU_INSTANCE_STATE_STOPPING:
        return "stopping";
    default:
        return "ended";
    }
}

/* A linear level in dB, METER_FLOOR_DB or less for silence. */
static double level_db(float level) {
    return level > 0.000001f ? 20.0 * log10((double)level) : -120.0;
}

/* The width of a meter bar in percent for a level in dB. */
static double meter_width(double db) {
    return clamp((db - METER_FLOOR_DB) / -METER_FLOOR_DB, 0.0, 1.0) * 100.0;
}

static void read_voices(room_state* room) {
    rkau_debug_voice voices[ROOM_VOICE_ROWS];
    uint32_t count = 0;
    uint32_t index;
    memset(voices, 0, sizeof(voices));
    voices[0].struct_size = sizeof(voices[0]);
    check(room, rkau_debug_get_voices(room->audio, voices, ROOM_VOICE_ROWS, &count),
          "read the voices");
    room->live_instances = (int32_t)count;
    room->voice_rows = count < ROOM_VOICE_ROWS ? count : ROOM_VOICE_ROWS;
    for (index = 0; index < room->voice_rows; ++index) {
        const rkau_debug_voice* voice = &voices[index];
        room_voice_row* row = &room->voices[index];
        /* The name of a file by path is its path. */
        const size_t name = files_tab_name_start(voice->event_name, voice->event_name_length);
        copy_text(row->event, sizeof(row->event), voice->event_name + name,
                  voice->event_name_length - name);
        copy_text(row->bus, sizeof(row->bus), voice->bus_name, voice->bus_name_length);
        copy_text(row->state, sizeof(row->state), state_name(voice->state),
                  strlen(state_name(voice->state)));
        row->priority = (int32_t)voice->priority;
        if (voice->loudness_db <= RKAU_DEBUG_SILENCE_DB) {
            snprintf(row->loudness, sizeof(row->loudness), "silent");
        } else {
            snprintf(row->loudness, sizeof(row->loudness), "%.1f dB", (double)voice->loudness_db);
        }
        if (voice->spatial != 0) {
            const double x = (double)voice->position.x;
            const double y = (double)voice->position.y;
            const double z = (double)voice->position.z;
            snprintf(row->distance, sizeof(row->distance), "%.0f m", sqrt(x * x + y * y + z * z));
        } else {
            snprintf(row->distance, sizeof(row->distance), "2D");
        }
    }
}

static void read_meters(room_state* room) {
    size_t index;
    for (index = 0; index < ROOM_METERS; ++index) {
        rkau_debug_bus_levels levels;
        room_meter* meter = &room->meters[index];
        double peak = -120.0;
        double rms = -120.0;
        uint32_t channel;
        memset(&levels, 0, sizeof(levels));
        levels.struct_size = sizeof(levels);
        check(room, rkau_debug_get_bus_levels(room->audio, room->meter_buses[index], &levels),
              "read the bus levels");
        for (channel = 0; channel < levels.channel_count && channel < RKAU_DEBUG_MAX_CHANNELS;
             ++channel) {
            const double channel_peak = level_db(levels.peak[channel]);
            const double channel_rms = level_db(levels.rms[channel]);
            peak = channel_peak > peak ? channel_peak : peak;
            rms = channel_rms > rms ? channel_rms : rms;
        }
        meter->peak = meter_width(peak);
        meter->rms = meter_width(rms);
        if (peak <= METER_FLOOR_DB) {
            snprintf(meter->text, sizeof(meter->text), "-inf");
        } else {
            snprintf(meter->text, sizeof(meter->text), "%.1f", peak);
        }
    }
}

static void read_render_times(room_state* room) {
    rkau_debug_render_times times;
    memset(&times, 0, sizeof(times));
    times.struct_size = sizeof(times);
    check(room, rkau_debug_get_render_times(room->audio, &times), "read the render times");
    snprintf(room->render_text, sizeof(room->render_text),
             "%.0f us average, %.0f us max, load %.1f%%", (double)times.average_microseconds,
             (double)times.max_microseconds, 100.0 * (double)times.average_load);
}

static void read_pools(room_state* room) {
    static const char* const names[] = {"instances", "voices", "streams", "markers"};
    static const rkau_debug_pool pools[] = {RKAU_DEBUG_POOL_INSTANCES, RKAU_DEBUG_POOL_VOICES,
                                            RKAU_DEBUG_POOL_STREAMS, RKAU_DEBUG_POOL_MARKERS};
    size_t used = 0;
    size_t index;
    room->pool_text[0] = '\0';
    for (index = 0; index < sizeof(pools) / sizeof(pools[0]); ++index) {
        rkau_debug_pool_use use;
        int written;
        memset(&use, 0, sizeof(use));
        use.struct_size = sizeof(use);
        check(room, rkau_debug_get_pool(room->audio, pools[index], &use), "read a pool");
        written =
            snprintf(room->pool_text + used, sizeof(room->pool_text) - used, "%s%s %u/%u",
                     index == 0 ? "" : ", ", names[index], (unsigned)use.used, (unsigned)use.size);
        if (written < 0 || (size_t)written >= sizeof(room->pool_text) - used) {
            break;
        }
        used += (size_t)written;
    }
}

static void read_memory(room_state* room) {
    uint64_t current = 0;
    uint64_t peak = 0;
    rkau_memory_tag tag;
    rkau_debug_counters counters;
    for (tag = RKAU_MEMORY_TAG_CONTEXT; tag <= RKAU_MEMORY_TAG_PLUGIN; ++tag) {
        rkau_debug_memory memory;
        memset(&memory, 0, sizeof(memory));
        memory.struct_size = sizeof(memory);
        check(room, rkau_debug_get_memory(room->audio, tag, &memory), "read the memory");
        current += memory.current_bytes;
        peak += memory.peak_bytes;
    }
    snprintf(room->memory_text, sizeof(room->memory_text), "%.1f MiB now, %.1f MiB peak",
             (double)current / (1024.0 * 1024.0), (double)peak / (1024.0 * 1024.0));
    memset(&counters, 0, sizeof(counters));
    counters.struct_size = sizeof(counters);
    check(room, rkau_debug_get_counters(room->audio, &counters), "read the counters");
    snprintf(room->counter_text, sizeof(room->counter_text),
             "%llu stream underruns, %llu dropped markers",
             (unsigned long long)counters.stream_underruns,
             (unsigned long long)counters.dropped_markers);
}

static void read_debug_data(room_state* room) {
    read_voices(room);
    read_meters(room);
    read_render_times(room);
    read_pools(room);
    read_memory(room);
}

/* Adds the failed calls of a tab to the ones of the room. */
static void count_tab_failures(room_state* room, const char* tab, int* failures, const char* call) {
    char text[96];
    if (*failures != 0) {
        snprintf(text, sizeof(text), "%s tab: cannot %s", tab, call);
        write_log(room, text);
        room->failures += *failures;
        *failures = 0;
    }
}

void room_update(room_state* room, float delta_time) {
    const double dt = delta_time > 0.0f ? (double)delta_time : 0.0;
    size_t index;
    apply_controls(room);
    /* A game that waits does not walk or move: its sounds wait on the paused
     * bus. */
    if (!game_waits(room)) {
        walk(room, dt);
        fly(room, dt);
    } else {
        fly(room, 0.0);
    }
    music_tab_apply(&room->tab);
    check(room, rkau_context_update(room->audio, delta_time), "rkau_context_update");
    music_tab_read_beat(&room->tab, room->clock.now(room->clock.user_data));
    files_tab_read(&room->files);
    count_tab_failures(room, "Music", &room->tab.failures, room->tab.failed_call);
    count_tab_failures(room, "Files", &room->files.failures, room->files.failed_call);
    room->debug_wait -= dt;
    if (room->debug_wait <= 0.0) {
        room->debug_wait = DEBUG_INTERVAL;
        read_debug_data(room);
    }
    /* The problems of this frame are old for the reloads of the next
     * frames. */
    for (index = 0; index < ROOM_PROBLEM_FILES; ++index) {
        room->problems[index].fresh = false;
    }
}

/* ---- The sounds of the UI ---- */

/* Keeps the name of a UI sound that played for the tour, and logs it. */
static void note_ui_sound(room_state* room, const char* name, int length) {
    char text[80];
    const size_t used = strlen(room->ui_sounds);
    snprintf(room->ui_sounds + used, sizeof(room->ui_sounds) - used, "%s%.*s", used == 0 ? "" : " ",
             length, name);
    snprintf(text, sizeof(text), "ui sound: %.*s", length, name);
    write_log(room, text);
}

/* Rakit UI only gives the name of a sound. The room finds the event of that
 * name at each sound, so a saved events.toml can add or remove events. An
 * input gives a few sounds at most, so the search costs nothing that a player
 * can notice. */
void room_play_ui_sound(void* user_data, const rkui_sound* sound) {
    room_state* room = user_data;
    rkau_event_id event = 0;
    char text[160];
    char source[80];
    /* A name of more than 60 bytes is cut in the panel and the log, but not
     * inside a UTF-8 character: the bytes 10xxxxxx continue one. */
    int shown = sound->name_length < 60 ? (int)sound->name_length : 60;
    while (shown > 0 && (size_t)shown < sound->name_length &&
           ((unsigned char)sound->name[shown] & 0xC0u) == 0x80u) {
        --shown;
    }
    if (is_text(sound->name, sound->name_length, ROOM_BEAT_PRESS)) {
        room_do(room, ROOM_PRESS_BEAT);
        note_ui_sound(room, sound->name, shown);
        return;
    }
    if (rkau_event_find(room->audio, sound->name, sound->name_length, &event) != RKAU_OK) {
        snprintf(text, sizeof(text),
                 "Warning: room.css names the sound \"%.*s\", but events.toml has no event with "
                 "that name.",
                 shown, sound->name);
        snprintf(source, sizeof(source), "%s%.*s", ui_sound_source, shown, sound->name);
        keep_problem(room, source, strlen(source), text);
        ++room->file_problems;
        write_log(room, text);
        return;
    }
    check(room, rkau_event_play(room->audio, event, NULL), "play a UI sound");
    note_ui_sound(room, sound->name, shown);
}

/* ---- Notifications and files ---- */

void room_notify(void* user_data, const rkau_notification* notification) {
    room_state* room = user_data;
    char text[200];
    if (notification->type == RKAU_NOTIFICATION_ENDED && room->music != 0 &&
        notification->instance == room->music) {
        /* The music loops, so it ends only when its stream cannot read the
         * file: the file changed or went away while it played. The control
         * shows that the music is off. */
        room->music = 0;
        room->music_on = false;
        room->music_applied = false;
        keep_problem(room, music_source, sizeof(music_source) - 1,
                     "Warning: the music stopped: its stream cannot read sounds/music.ogg. Press "
                     "Play music to start it again.");
        write_log(room, "music: stopped, the stream cannot read its file");
        return;
    }
    if (notification->type == RKAU_NOTIFICATION_ENDED) {
        files_tab_ended(&room->files, notification->instance);
    }
    if (notification->instance != room->line || room->line == 0) {
        return;
    }
    switch (notification->type) {
    case RKAU_NOTIFICATION_MARKER:
        /* The start of a region: its name is the subtitle. */
        if (notification->marker_length == 0) {
            break;
        }
        copy_text(room->subtitle, sizeof(room->subtitle), notification->marker_name,
                  notification->marker_name_length);
        room->subtitle_marker = notification->marker_id;
        ++room->subtitles_shown;
        snprintf(text, sizeof(text), "subtitle: %s", room->subtitle);
        write_log(room, text);
        break;
    case RKAU_NOTIFICATION_MARKER_END:
        if (notification->marker_id == room->subtitle_marker) {
            room->subtitle[0] = '\0';
            room->subtitle_marker = 0;
        }
        break;
    case RKAU_NOTIFICATION_ENDED:
        room->subtitle[0] = '\0';
        room->subtitle_marker = 0;
        room->line = 0;
        write_log(room, "dialog: the line ended");
        break;
    default:
        break;
    }
}

void room_show_problem(room_state* room, const char* source, size_t source_length,
                       const rkau_diagnostic* diagnostic) {
    char text[sizeof(room->problems[0].text)];
    const char* file = diagnostic->file;
    size_t file_length = diagnostic->file_length;
    size_t message_length = 0;
    size_t index;
    /* The panel shows the name of the file with no folder, and the first
     * line of the message. */
    for (index = 0; index < diagnostic->file_length; ++index) {
        if (diagnostic->file[index] == '/' || diagnostic->file[index] == '\\') {
            file = diagnostic->file + index + 1;
            file_length = diagnostic->file_length - index - 1;
        }
    }
    while (message_length < diagnostic->message_length &&
           diagnostic->message[message_length] != '\n') {
        ++message_length;
    }
    snprintf(text, sizeof(text), "%s: %.*s:%u:%u: %.*s",
             diagnostic->severity == RKAU_SEVERITY_ERROR ? "Error" : "Warning", (int)file_length,
             file, (unsigned)diagnostic->line, (unsigned)diagnostic->column, (int)message_length,
             diagnostic->message);
    keep_problem(room, source, source_length, text);
    ++room->file_problems;
}

void room_show_reload(room_state* room, const char* source, size_t source_length, int loaded) {
    char quoted[100];
    const bool is_events = is_text(source, source_length, "events.toml");
    /* Only these files can fix the name of a UI sound. */
    const bool has_ui_sounds = is_events || is_text(source, source_length, ROOM_UI_FILES);
    size_t index;
    snprintf(room->reload_status, sizeof(room->reload_status), "%s %.*s",
             loaded ? "Loaded again:" : "Kept the old data of", (int)source_length, source);
    /* A warning about a sound file names it in quotes, and is a problem of
     * the event file: a load of the sound file with no new problem fixes it
     * too. */
    snprintf(quoted, sizeof(quoted), "'%.*s'", (int)source_length, source);
    for (index = 0; index < ROOM_PROBLEM_FILES; ++index) {
        room_problem* slot = &room->problems[index];
        const bool same = is_text(source, source_length, slot->source);
        /* A load does not report the problem of a UI sound, so that problem is
         * always from before the load. It shows again at the next sound when
         * the load did not fix it. */
        const bool of_ui_sound =
            strncmp(slot->source, ui_sound_source, sizeof(ui_sound_source) - 1) == 0;
        /* A sound file can have the wrong length for the bars of its section.
         * events.toml has the number of the bars, so a load of it can fix the
         * problem. When it does not, the next start of the section reports it
         * again. */
        const bool of_bars = is_events && strstr(slot->text, "the bars of its section") != NULL;
        const bool fixed =
            of_ui_sound ? has_ui_sounds
                        : !slot->fresh && (same || of_bars || strstr(slot->text, quoted) != NULL);
        if (loaded && slot->used && fixed) {
            slot->used = false;
        }
        slot->fresh = false;
    }
    show_problems(room);
}

/* ---- The UI model ---- */

static int bind_value(rkui_context* ui, rkui_model model, const char* name, rkui_binding_type type,
                      const void* data, uint32_t flags) {
    rkui_binding binding;
    memset(&binding, 0, sizeof(binding));
    binding.struct_size = sizeof(binding);
    binding.type = type;
    binding.flags = flags;
    binding.data = data;
    return rkui_model_bind(ui, model, name, strlen(name), &binding) == RKUI_OK;
}

static int bind_item(rkui_item* item, const char* name, rkui_binding_type type, const void* data) {
    rkui_binding binding;
    memset(&binding, 0, sizeof(binding));
    binding.struct_size = sizeof(binding);
    binding.type = type;
    binding.data = data;
    return rkui_item_bind(item, name, strlen(name), &binding) == RKUI_OK;
}

static uint32_t voice_count(void* user_data) {
    return ((const room_state*)user_data)->voice_rows;
}

static void bind_voice(void* user_data, uint32_t index, rkui_item* item) {
    const room_voice_row* row = &((const room_state*)user_data)->voices[index];
    bind_item(item, "event", RKUI_BINDING_STRING, row->event);
    bind_item(item, "bus", RKUI_BINDING_STRING, row->bus);
    bind_item(item, "state", RKUI_BINDING_STRING, row->state);
    bind_item(item, "priority", RKUI_BINDING_INT32, &row->priority);
    bind_item(item, "loudness", RKUI_BINDING_STRING, row->loudness);
    bind_item(item, "distance", RKUI_BINDING_STRING, row->distance);
}

static uint32_t meter_count(void* user_data) {
    (void)user_data;
    return ROOM_METERS;
}

static void bind_meter(void* user_data, uint32_t index, rkui_item* item) {
    const room_meter* meter = &((const room_state*)user_data)->meters[index];
    bind_item(item, "name", RKUI_BINDING_STRING, meter->name);
    bind_item(item, "peak", RKUI_BINDING_DOUBLE, &meter->peak);
    bind_item(item, "rms", RKUI_BINDING_DOUBLE, &meter->rms);
    bind_item(item, "text", RKUI_BINDING_STRING, meter->text);
}

static uint32_t lamp_count(void* user_data) {
    return ((const room_state*)user_data)->tab.lamp_count;
}

static void bind_lamp(void* user_data, uint32_t index, rkui_item* item) {
    const music_lamp* lamp = &((const room_state*)user_data)->tab.lamps[index];
    bind_item(item, "number", RKUI_BINDING_INT32, &lamp->number);
    bind_item(item, "lit", RKUI_BINDING_BOOLEAN, &lamp->lit);
    bind_item(item, "size", RKUI_BINDING_DOUBLE, &lamp->size);
    bind_item(item, "glow", RKUI_BINDING_DOUBLE, &lamp->glow);
}

static uint32_t hit_count(void* user_data) {
    return ((const room_state*)user_data)->tab.hit_count;
}

static void bind_hit(void* user_data, uint32_t index, rkui_item* item) {
    const music_hit* hit = &((const room_state*)user_data)->tab.hits[index];
    bind_item(item, "place", RKUI_BINDING_DOUBLE, &hit->place);
    bind_item(item, "last", RKUI_BINDING_BOOLEAN, &hit->last);
}

static uint32_t tap_count(void* user_data) {
    (void)user_data;
    return MUSIC_TAB_TAPS;
}

static void bind_tap(void* user_data, uint32_t index, rkui_item* item) {
    bind_item(item, "done", RKUI_BINDING_BOOLEAN,
              &((const room_state*)user_data)->tab.tap_done[index]);
}

static int bind_list(rkui_context* ui, rkui_model model, const char* name, room_state* room,
                     uint32_t (*count)(void*), void (*bind)(void*, uint32_t, rkui_item*)) {
    rkui_binding binding;
    memset(&binding, 0, sizeof(binding));
    binding.struct_size = sizeof(binding);
    binding.type = RKUI_BINDING_LIST;
    binding.list.user_data = room;
    binding.list.count = count;
    binding.list.bind_item = bind;
    return rkui_model_bind(ui, model, name, strlen(name), &binding) == RKUI_OK;
}

/* The values of the Music tab. */
static int bind_music_tab(room_state* room, rkui_context* ui, rkui_model model) {
    const music_tab* tab = &room->tab;
    const struct {
        const char* name;
        rkui_binding_type type;
        const void* data;
        uint32_t flags;
    } values[] = {
        {"music_page", RKUI_BINDING_BOOLEAN, &room->music_page, 0},
        {"intensity", RKUI_BINDING_DOUBLE, &tab->intensity, RKUI_BINDING_WRITABLE},
        {"section", RKUI_BINDING_STRING, tab->section, 0},
        {"next_section", RKUI_BINDING_STRING, tab->next_section, 0},
        {"place_text", RKUI_BINDING_STRING, tab->place_text, 0},
        {"next_text", RKUI_BINDING_STRING, tab->next_text, 0},
        {"verdict", RKUI_BINDING_STRING, tab->verdict, 0},
        {"timing_text", RKUI_BINDING_STRING, tab->timing_text, 0},
        {"on_beat", RKUI_BINDING_BOOLEAN, &tab->on_beat, 0},
        {"combo", RKUI_BINDING_INT32, &tab->combo, 0},
        {"calibrating", RKUI_BINDING_BOOLEAN, &tab->calibrating, 0},
        {"calibrated", RKUI_BINDING_BOOLEAN, &tab->calibrated, 0},
        {"tap_count", RKUI_BINDING_INT32, &tab->tap_count, 0},
        {"correction_text", RKUI_BINDING_STRING, tab->correction_text, 0},
    };
    size_t index;
    int ok = 1;
    for (index = 0; index < sizeof(values) / sizeof(values[0]); ++index) {
        ok = ok && bind_value(ui, model, values[index].name, values[index].type, values[index].data,
                              values[index].flags);
    }
    ok = ok && bind_list(ui, model, "lamps", room, lamp_count, bind_lamp);
    ok = ok && bind_list(ui, model, "hits", room, hit_count, bind_hit);
    return ok && bind_list(ui, model, "taps", room, tap_count, bind_tap);
}

/* The values of the Files tab. */
static int bind_files_tab(room_state* room, rkui_context* ui, rkui_model model) {
    files_tab* tab = &room->files;
    return bind_value(ui, model, "files_page", RKUI_BINDING_BOOLEAN, &room->files_page, 0) &&
           bind_value(ui, model, "file_playing", RKUI_BINDING_BOOLEAN, &tab->playing, 0) &&
           bind_value(ui, model, "file_loop", RKUI_BINDING_BOOLEAN, &tab->loop,
                      RKUI_BINDING_WRITABLE) &&
           bind_value(ui, model, "file_mode", RKUI_BINDING_STRING, tab->mode, 0) &&
           bind_value(ui, model, "file_name", RKUI_BINDING_STRING, tab->name, 0) &&
           bind_value(ui, model, "file_time", RKUI_BINDING_STRING, tab->time_text, 0) &&
           bind_value(ui, model, "file_length", RKUI_BINDING_STRING, tab->length_text, 0) &&
           bind_value(ui, model, "file_progress", RKUI_BINDING_DOUBLE, &tab->progress, 0);
}

int room_attach_ui(room_state* room, rkui_context* ui) {
    static const struct {
        const char* name;
        rkui_function function;
    } functions[] = {
        {"toggle_music", toggle_music},
        {"set_surface", set_surface},
        {"play_line", play_line},
        {"show_tab", show_tab},
        {"play_section", play_section},
        {"stop_section", stop_section},
        {"toggle_calibration", toggle_calibration},
        {"reset_correction", reset_correction},
        {"toggle_file", toggle_file},
        {"set_file_mode", set_file_mode},
    };
    const uint32_t writable = RKUI_BINDING_WRITABLE;
    rkui_model model = 0;
    size_t index;
    int ok;
    room->ui = ui;
    for (index = 0; index < sizeof(functions) / sizeof(functions[0]); ++index) {
        if (rkui_register_function(ui, functions[index].name, strlen(functions[index].name),
                                   functions[index].function, room) != RKUI_OK) {
            return 0;
        }
    }
    ok = rkui_model_create(ui, "room", 4, &model) == RKUI_OK;
    /* The controls: the checkboxes and the ranges write them. */
    ok = ok && bind_value(ui, model, "music_on", RKUI_BINDING_BOOLEAN, &room->music_on, 0);
    ok = ok && bind_value(ui, model, "paused", RKUI_BINDING_BOOLEAN, &room->paused, writable);
    ok = ok && bind_value(ui, model, "walking", RKUI_BINDING_BOOLEAN, &room->walking, writable);
    ok = ok && bind_value(ui, model, "moving", RKUI_BINDING_BOOLEAN, &room->moving, writable);
    ok = ok && bind_value(ui, model, "hall", RKUI_BINDING_BOOLEAN, &room->hall, writable);
    ok = ok && bind_value(ui, model, "mono", RKUI_BINDING_BOOLEAN, &room->mono, writable);
    ok = ok && bind_value(ui, model, "surface", RKUI_BINDING_STRING, room->surface, 0);
    ok =
        ok && bind_value(ui, model, "walk_speed", RKUI_BINDING_DOUBLE, &room->walk_speed, writable);
    ok = ok && bind_value(ui, model, "fly_speed", RKUI_BINDING_DOUBLE, &room->fly_speed, writable);
    ok = ok && bind_value(ui, model, "path_size", RKUI_BINDING_DOUBLE, &room->path_size, writable);
    for (index = 0; index < ROOM_VOLUMES; ++index) {
        ok = ok && bind_value(ui, model, volume_names[index].value, RKUI_BINDING_DOUBLE,
                              &room->volumes[index].position, writable);
    }
    /* What the room shows. */
    ok = ok && bind_value(ui, model, "subtitle", RKUI_BINDING_STRING, room->subtitle, 0);
    ok = ok && bind_value(ui, model, "reload_status", RKUI_BINDING_STRING, room->reload_status, 0);
    ok = ok && bind_value(ui, model, "problem", RKUI_BINDING_STRING, room->problem, 0);
    ok = ok && bind_value(ui, model, "dot_x", RKUI_BINDING_DOUBLE, &room->dot_x, 0);
    ok = ok && bind_value(ui, model, "dot_y", RKUI_BINDING_DOUBLE, &room->dot_y, 0);
    ok = ok && bind_value(ui, model, "source_text", RKUI_BINDING_STRING, room->source_text, 0);
    ok = ok && bind_value(ui, model, "render_text", RKUI_BINDING_STRING, room->render_text, 0);
    ok = ok && bind_value(ui, model, "pool_text", RKUI_BINDING_STRING, room->pool_text, 0);
    ok = ok && bind_value(ui, model, "memory_text", RKUI_BINDING_STRING, room->memory_text, 0);
    ok = ok && bind_value(ui, model, "counter_text", RKUI_BINDING_STRING, room->counter_text, 0);
    ok =
        ok && bind_value(ui, model, "live_instances", RKUI_BINDING_INT32, &room->live_instances, 0);
    ok = ok && bind_music_tab(room, ui, model) && bind_files_tab(room, ui, model);
    ok = ok && bind_list(ui, model, "voices", room, voice_count, bind_voice);
    ok = ok && bind_list(ui, model, "meters", room, meter_count, bind_meter);
    return ok;
}
