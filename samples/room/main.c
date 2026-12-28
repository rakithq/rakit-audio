/*
 * The sound test room: a tour of Rakit Audio in one window, with on-screen
 * controls from Rakit UI (room.html and room.css) and the debug data of the
 * audio context on the right. README.md lists each part of the tour with its
 * control and its key.
 *
 * room.c has the game side: the actions of the controls, the logic of each
 * frame and the values that the window shows. This file has the window, the
 * audio device, the files, the input and the frame loop.
 *
 * The program reads all of its files next to its program file, through two
 * desktop file watches: one for the audio context (events.toml, mix.toml and
 * the sounds) and one for the UI (room.html, room.css and the fonts). Save a
 * file while the room runs, and the change applies at once. An event or mix
 * file with an error keeps the old data, and the hot reload panel shows the
 * error.
 *
 *   room           opens the window; close it or press Esc to stop
 *   room --auto    runs a tour of all parts but hot reload on a timer with
 *                  no window, then stops. It fails on an error or a warning
 *                  in a file, a failed call, or a part that does not work
 *                  (README.md has the list), so that a test can run it with
 *                  the dummy audio driver of SDL3.

 *   room --screenshot FILE [STEP]...
 *                  runs the steps with no window and draws the last frame to
 *                  FILE (PNG when FILE ends in ".png", else BMP)
 *
 * The steps of --screenshot, each one followed by an update:
 *
 *   key K          presses the key K of the room (README.md), for example
 *                  "key m" plays the music
 *   click X Y      moves the pointer to X, Y (CSS px) and clicks there
 *   wait SECONDS   runs the room for SECONDS of real time, at 60 updates in
 *                  a second
 *   file PATH      plays the sound file at PATH, as a drop on the window does
 */
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_audio_desktop.h"
#include "rakit_audio_sdl3.h"
#include "rakit_ui.h"
#include "rakit_ui_desktop.h"
#include "rakit_ui_sdl3_gpu.h"
#include "room.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define WINDOW_WIDTH 1280
#define WINDOW_HEIGHT 720
/* The time of a frame of --auto and of the wait step. */
#define FRAME_NS (SDL_NS_PER_SECOND / 60)

/* ---- Host side: memory, logs and diagnostics ---- */

static void* audio_allocate(void* user_data, size_t size, size_t alignment, rkau_memory_tag tag) {
    (void)user_data;
    (void)tag;
    return SDL_aligned_alloc(alignment, size);
}

static void audio_deallocate(void* user_data, void* memory, size_t size, size_t alignment,
                             rkau_memory_tag tag) {
    (void)user_data;
    (void)size;
    (void)alignment;
    (void)tag;
    SDL_aligned_free(memory);
}

static void* ui_allocate(void* user_data, size_t size, size_t alignment, rkui_memory_tag tag) {
    (void)user_data;
    (void)tag;
    return SDL_aligned_alloc(alignment, size);
}

static void ui_deallocate(void* user_data, void* memory, size_t size, size_t alignment,
                          rkui_memory_tag tag) {
    (void)user_data;
    (void)size;
    (void)alignment;
    (void)tag;
    SDL_aligned_free(memory);
}

static void log_line(void* user_data, const char* text) {
    (void)user_data;
    SDL_Log("%s", text);
}

/* Logs a warning or an error in an audio file, and shows it in the hot
 * reload panel. The user data is the room. */
static void report_audio(void* user_data, const rkau_diagnostic* diagnostic) {
    SDL_Log("%s: %.*s:%u:%u: %.*s",
            diagnostic->severity == RKAU_SEVERITY_ERROR ? "error" : "warning",
            (int)diagnostic->file_length, diagnostic->file, (unsigned)diagnostic->line,
            (unsigned)diagnostic->column, (int)diagnostic->message_length, diagnostic->message);
    room_show_problem((room_state*)user_data, diagnostic->file, diagnostic->file_length,
                      diagnostic);
}

/* The files of the UI load again together, so their problems are one row
 * of the hot reload panel. */
static const char ui_files[] = ROOM_UI_FILES;

/* The same for a file of the UI. */
static void report_ui(void* user_data, const rkui_diagnostic* diagnostic) {
    rkau_diagnostic same;
    SDL_zero(same);
    same.struct_size = sizeof(same);
    same.severity =
        diagnostic->severity == RKUI_SEVERITY_ERROR ? RKAU_SEVERITY_ERROR : RKAU_SEVERITY_WARNING;
    same.file = diagnostic->file;
    same.file_length = diagnostic->file_length;
    same.line = diagnostic->line;
    same.column = diagnostic->column;
    same.message = diagnostic->message;
    same.message_length = diagnostic->message_length;
    SDL_Log("%s: %.*s:%u:%u: %.*s",
            diagnostic->severity == RKUI_SEVERITY_ERROR ? "error" : "warning",
            (int)diagnostic->file_length, diagnostic->file, (unsigned)diagnostic->line,
            (unsigned)diagnostic->column, (int)diagnostic->message_length, diagnostic->message);
    room_show_problem((room_state*)user_data, ui_files, sizeof(ui_files) - 1, &same);
}

/* ---- Host side: audio files and streams ---- */

/* The file interface of the audio watch, with a count of the loads that
 * failed: a missing sound file is only a warning for the library. */
typedef struct counted_files {
    rkau_file_interface files;
    int failed_loads;
} counted_files;

static rkau_result counted_load(void* user_data, const char* path, size_t path_length,
                                const void** out_data, size_t* out_size) {
    counted_files* counted = user_data;
    const rkau_result result =
        counted->files.load(counted->files.user_data, path, path_length, out_data, out_size);
    if (result != RKAU_OK) {
        ++counted->failed_loads;
        SDL_Log("cannot read %.*s", (int)path_length, path);
    }
    return result;
}

static void counted_release(void* user_data, const void* data, size_t size) {
    const counted_files* counted = user_data;
    counted->files.release(counted->files.user_data, data, size);
}

/* The stream interface: the music plays from its file a block at a time. The
 * desktop streams read the blocks on their own thread. The room only counts the
 * files that do not open. */
typedef struct counted_streams {
    rkau_stream_interface streams;
    counted_files* files;
} counted_streams;

static rkau_result counted_open(void* user_data, const char* path, size_t path_length,
                                void** out_stream, uint64_t* out_size) {
    const counted_streams* counted = user_data;
    const rkau_result result =
        counted->streams.open(counted->streams.user_data, path, path_length, out_stream, out_size);
    if (result != RKAU_OK) {
        ++counted->files->failed_loads;
        SDL_Log("cannot open the stream %.*s", (int)path_length, path);
    }
    return result;
}

static rkau_result counted_read(void* user_data, void* stream, uint64_t offset, void* buffer,
                                size_t size, rkau_stream_request* request) {
    const counted_streams* counted = user_data;
    return counted->streams.read(counted->streams.user_data, stream, offset, buffer, size, request);
}

static void counted_close(void* user_data, void* stream) {
    const counted_streams* counted = user_data;
    counted->streams.close(counted->streams.user_data, stream);
}

/* ---- The audio side ---- */

typedef struct audio_host {
    rkau_desktop_files* files;
    rkau_desktop_watch* watch;
    rkau_desktop_streams* streams;
    counted_files counted;
    counted_streams counted_streams;
    rkau_context* context;
    rkau_sdl3_device* device;
} audio_host;

/* Loads a file of the context for the first time. Gives 0 on failure. */
static int load_audio_file(audio_host* audio, const char* path, int mix) {
    const rkau_result result = mix ? rkau_mix_load(audio->context, path, strlen(path))
                                   : rkau_event_file_load(audio->context, path, strlen(path));
    if (result != RKAU_OK) {
        SDL_Log("cannot load %s next to the program (result %d)", path, (int)result);
        return 0;
    }
    return 1;
}

/* Gives the delay of the audio device to the Music tab. With no answer, the
 * room keeps the old one. */
static void read_device_delay(const audio_host* audio, room_state* room) {
    float seconds = 0.0f;
    if (rkau_sdl3_device_get_delay(audio->device, &seconds) == RKAU_OK) {
        music_tab_set_device_delay(&room->tab, seconds);
        SDL_Log("delay of the audio device: %.1f ms", (double)seconds * 1000.0);
    }
}

/* Makes the audio context in the format of the default device, loads the
 * files of the room, turns on all debug data and opens the device. */
static int start_audio(audio_host* audio, room_state* room) {
    const char* base = SDL_GetBasePath();
    uint32_t sample_rate = 0;
    uint32_t channel_count = 0;
    rkau_context_desc desc;
    rkau_debug_desc debug;
    rkau_result result;
    if (rkau_sdl3_get_default_format(&sample_rate, &channel_count) != RKAU_OK) {
        SDL_Log("no default audio device: %s", SDL_GetError());
        return 0;
    }
    SDL_Log("output: %u Hz, %u channels, audio driver %s", (unsigned)sample_rate,
            (unsigned)channel_count, SDL_GetCurrentAudioDriver());
    if (rkau_desktop_files_create(base, base == NULL ? 0 : strlen(base), &audio->files) !=
            RKAU_OK ||
        rkau_desktop_watch_create(audio->files, &audio->watch) != RKAU_OK ||
        rkau_desktop_watch_get_interface(audio->watch, &audio->counted.files) != RKAU_OK ||
        rkau_desktop_streams_create(audio->files, &audio->streams) != RKAU_OK ||
        rkau_desktop_streams_get_interface(audio->streams, &audio->counted_streams.streams) !=
            RKAU_OK) {
        SDL_Log("cannot make the desktop file interface and streams");
        return 0;
    }
    SDL_zero(desc);
    desc.struct_size = sizeof(desc);
    desc.version = RKAU_VERSION;
    desc.sample_rate = sample_rate;
    desc.channel_count = channel_count;
    desc.allocator.allocate = audio_allocate;
    desc.allocator.deallocate = audio_deallocate;
    desc.files.user_data = &audio->counted;
    desc.files.load = counted_load;
    desc.files.release = counted_release;
    desc.diagnostics.user_data = room;
    desc.diagnostics.report = report_audio;
    desc.notifications.user_data = room;
    desc.notifications.notify = room_notify;
    /* The clock of SDL gives the times of the input events too, so the room can
     * tell if a press was on the beat. */
    if (rkau_sdl3_get_clock(&desc.clock) != RKAU_OK) {
        SDL_Log("no clock");
        return 0;
    }
    room->clock = desc.clock;
    audio->counted_streams.files = &audio->counted;
    desc.streams.user_data = &audio->counted_streams;
    desc.streams.open = counted_open;
    desc.streams.read = counted_read;
    desc.streams.close = counted_close;
    if (rkau_context_create(&desc, &audio->context) != RKAU_OK) {
        SDL_Log("cannot make the audio context");
        return 0;
    }
    if (!load_audio_file(audio, "events.toml", 0) || !load_audio_file(audio, "mix.toml", 1) ||
        !room_start(room, audio->context)) {
        return 0;
    }
    SDL_zero(debug);
    debug.struct_size = sizeof(debug);
    debug.flags = RKAU_DEBUG_ALL;
    if (rkau_desktop_clock_get(&debug.clock) != RKAU_OK ||
        rkau_debug_enable(audio->context, &debug) != RKAU_OK) {
        SDL_Log("cannot turn on the debug data");
        return 0;
    }
    result = rkau_sdl3_device_open(audio->context, sample_rate, channel_count, &audio->device);
    if (result != RKAU_OK) {
        SDL_Log("cannot open the audio device (result %d): %s", (int)result, SDL_GetError());
        return 0;
    }
    read_device_delay(audio, room);
    return 1;
}

static void stop_audio(audio_host* audio) {
    /* The device stops its renders before the context goes. */
    rkau_sdl3_device_close(audio->device);
    /* The context can go only when all stream reads are complete. */
    rkau_desktop_streams_stop(audio->streams);
    rkau_context_destroy(audio->context);
    rkau_desktop_streams_destroy(audio->streams);
    rkau_desktop_watch_destroy(audio->watch);
    rkau_desktop_files_destroy(audio->files);
    SDL_zero(*audio);
}

/* Loads the audio files again that changed on the disk. */
static void reload_audio_files(audio_host* audio, room_state* room) {
    const char* path = NULL;
    size_t length = 0;
    while (rkau_desktop_watch_poll(audio->watch, &path, &length) == RKAU_OK && path != NULL) {
        const rkau_result result = rkau_file_changed(audio->context, path, length);
        SDL_Log("%s %.*s", result == RKAU_OK ? "loaded again:" : "kept the old data of",
                (int)length, path);
        room_show_reload(room, path, length, result == RKAU_OK);
    }
}

/* ---- The UI side ---- */

typedef struct ui_host {
    rkui_desktop_watch* watch;
    rkui_context* context;
    rkui_document document;
    char* html_path;
} ui_host;

/* Loads room.html. Gives 0 when it does not load. */
static int load_page(ui_host* ui) {
    if (rkui_document_load(ui->context, ui->html_path, strlen(ui->html_path), &ui->document) !=
        RKUI_OK) {
        ui->document = 0;
        SDL_Log("cannot load %s", ui->html_path);
        return 0;
    }
    return 1;
}

/* Makes the UI context with the textures of `renderer` (null: no glyphs and
 * no images in the draw list), attaches the room and loads room.html. */
static int start_ui(ui_host* ui, room_state* room, rkui_sdl3_gpu_renderer* renderer) {
    rkui_context_desc desc;
    SDL_zero(desc);
    desc.struct_size = sizeof(desc);
    desc.version = RKUI_VERSION;
    desc.allocator.allocate = ui_allocate;
    desc.allocator.deallocate = ui_deallocate;
    desc.diagnostics.user_data = room;
    desc.diagnostics.report = report_ui;
    desc.index_size = 2;
    /* The sounds that room.css names play as events of events.toml. */
    desc.sounds.user_data = room;
    desc.sounds.play = room_play_ui_sound;
    if (rkui_desktop_watch_create(&ui->watch) != RKUI_OK ||
        rkui_desktop_watch_get_file_interface(ui->watch, &desc.files) != RKUI_OK ||
        (renderer != NULL &&
         rkui_sdl3_gpu_renderer_get_texture_interface(renderer, &desc.textures) != RKUI_OK) ||
        rkui_context_create(&desc, &ui->context) != RKUI_OK) {
        SDL_Log("cannot make the Rakit UI context");
        return 0;
    }
    if (!room_attach_ui(room, ui->context)) {
        SDL_Log("cannot attach the room to the UI");
        return 0;
    }
    if (SDL_asprintf(&ui->html_path, "%sroom.html", SDL_GetBasePath()) < 0) {
        ui->html_path = NULL;
        return 0;
    }
    return load_page(ui);
}

/* Destroys the context, then the watch whose file interface it uses. */
static void stop_ui(ui_host* ui) {
    rkui_context_destroy(ui->context);
    rkui_desktop_watch_destroy(ui->watch);
    SDL_free(ui->html_path);
    SDL_zero(*ui);
}

/* Gives the saved UI files to the context. While room.html does not load, a
 * saved file loads it again. */
static void reload_ui_files(ui_host* ui, room_state* room) {
    uint32_t changed = 0;
    const rkui_result result = rkui_desktop_watch_poll(ui->watch, ui->context, &changed);
    if (result != RKUI_OK) {
        SDL_Log("a saved UI file has an error: the old page stays");
        room_show_reload(room, ui_files, sizeof(ui_files) - 1, 0);
        return;
    }
    if (changed == 0) {
        return;
    }
    if (ui->document == 0 && !load_page(ui)) {
        room_show_reload(room, ui_files, sizeof(ui_files) - 1, 0);
        return;
    }
    SDL_Log("loaded again: %u UI file(s)", (unsigned)changed);
    room_show_reload(room, ui_files, sizeof(ui_files) - 1, 1);
}

/* ---- The frame ---- */

typedef struct room_app {
    room_state room;
    audio_host audio;
    ui_host ui;
    /* The calibration was open at the last update. */
    bool calibration_open;
} room_app;

/* The player can hold a control with the mouse or a key while the calibration
 * opens over it. The hold ends there: a held range moves and plays its sound,
 * and a key that goes up in the calibration does not get to the UI. The press
 * of another button takes the click away from the hold. */
static void end_hold(rkui_context* context) {
    rkui_pointer_button(context, RKUI_POINTER_BUTTON_SECONDARY, 1, NULL);
    rkui_pointer_button(context, RKUI_POINTER_BUTTON_PRIMARY, 0, NULL);
    rkui_accept(context, 0, NULL);
    rkui_pointer_button(context, RKUI_POINTER_BUTTON_SECONDARY, 0, NULL);
}

/* Reads the saved files, runs the room and runs an update of the UI for a
 * target of width x height pixels. */
static int update(room_app* app, Uint32 width, Uint32 height, float delta_time) {
    rkui_viewport viewport;
    reload_audio_files(&app->audio, &app->room);
    reload_ui_files(&app->ui, &app->room);
    if (app->room.tab.calibrating && !app->calibration_open) {
        end_hold(app->ui.context);
    }
    app->calibration_open = app->room.tab.calibrating;
    room_update(&app->room, delta_time);
    SDL_zero(viewport);
    viewport.struct_size = sizeof(viewport);
    viewport.width = (float)width;
    viewport.height = (float)height;
    return rkui_set_viewport(app->ui.context, &viewport) == RKUI_OK &&
           rkui_update(app->ui.context, delta_time) == RKUI_OK;
}

/* Records the copy and the draw of the last update into the command buffer,
 * with a dark clear color. */
static int draw_frame(rkui_context* context, rkui_sdl3_gpu_renderer* renderer,
                      SDL_GPUCommandBuffer* command_buffer, SDL_GPUTexture* target, Uint32 width,
                      Uint32 height) {
    rkui_draw_list draw_list;
    SDL_GPUColorTargetInfo color_target;
    SDL_GPURenderPass* pass;
    SDL_zero(draw_list);
    draw_list.struct_size = sizeof(draw_list);
    if (rkui_render(context, &draw_list) != RKUI_OK ||
        rkui_sdl3_gpu_renderer_upload(renderer, command_buffer, &draw_list) != RKUI_OK) {
        SDL_Log("cannot make the UI frame");
        return 0;
    }
    SDL_zero(color_target);
    color_target.texture = target;
    color_target.clear_color.r = 0.04f;
    color_target.clear_color.g = 0.07f;
    color_target.clear_color.b = 0.13f;
    color_target.clear_color.a = 1.0f;
    color_target.load_op = SDL_GPU_LOADOP_CLEAR;
    color_target.store_op = SDL_GPU_STOREOP_STORE;
    pass = SDL_BeginGPURenderPass(command_buffer, &color_target, 1, NULL);
    rkui_sdl3_gpu_renderer_draw(renderer, command_buffer, pass, width, height);
    SDL_EndGPURenderPass(pass);
    return 1;
}

/* ---- Input ---- */

/* The keys of the room. README.md lists them. */
static const struct {
    SDL_Keycode key;
    room_action action;
} room_keys[] = {
    {SDLK_M, ROOM_TOGGLE_MUSIC},
    {SDLK_P, ROOM_TOGGLE_PAUSE},
    {SDLK_1, ROOM_SURFACE_STONE},
    {SDLK_2, ROOM_SURFACE_GRASS},
    {SDLK_W, ROOM_TOGGLE_WALK},
    {SDLK_LEFTBRACKET, ROOM_WALK_SLOWER},
    {SDLK_RIGHTBRACKET, ROOM_WALK_FASTER},
    {SDLK_O, ROOM_TOGGLE_MOVE},
    {SDLK_COMMA, ROOM_FLY_SLOWER},
    {SDLK_PERIOD, ROOM_FLY_FASTER},
    {SDLK_9, ROOM_PATH_SMALLER},
    {SDLK_0, ROOM_PATH_LARGER},
    {SDLK_H, ROOM_TOGGLE_HALL},
    {SDLK_N, ROOM_TOGGLE_MONO},
    {SDLK_L, ROOM_PLAY_LINE},
    {SDLK_T, ROOM_SWITCH_TAB},
    {SDLK_C, ROOM_MUSIC_CALM},
    {SDLK_B, ROOM_MUSIC_BATTLE},
    {SDLK_V, ROOM_MUSIC_VICTORY},
    {SDLK_S, ROOM_MUSIC_STOP},
    {SDLK_MINUS, ROOM_LESS_INTENSITY},
    {SDLK_EQUALS, ROOM_MORE_INTENSITY},
    {SDLK_X, ROOM_PRESS_BEAT},
    {SDLK_K, ROOM_TOGGLE_CALIBRATION},
    {SDLK_Z, ROOM_RESET_CORRECTION},
    {SDLK_F, ROOM_TOGGLE_FILE},
    {SDLK_R, ROOM_TOGGLE_FILE_LOOP},
};

/* Does the action of a key of the room. Gives 0 when the key has none. */
static int press_room_key(room_state* room, SDL_Keycode key) {
    size_t index;
    for (index = 0; index < SDL_arraysize(room_keys); ++index) {
        if (room_keys[index].key == key) {
            room_do(room, room_keys[index].action);
            return 1;
        }
    }
    return 0;
}

/* Gives a key to the calibration, which is over the page: the focus does not
 * move on the page under it, and Esc closes only the calibration. */
static void handle_calibration_key(room_state* room, const SDL_KeyboardEvent* key) {
    if (!key->down || key->repeat) {
        return;
    }
    if (key->key == SDLK_RETURN || key->key == SDLK_SPACE) {
        room_do(room, ROOM_PRESS_BEAT);
    } else if (key->key == SDLK_ESCAPE) {
        room_do(room, ROOM_TOGGLE_CALIBRATION);
    } else {
        press_room_key(room, key->key);
    }
}

/* Gives a key to the room or to the UI. Gives 0 for Esc. */
static int handle_key(room_app* app, const SDL_KeyboardEvent* key) {
    rkui_context* context = app->ui.context;
    if (app->room.tab.calibrating) {
        handle_calibration_key(&app->room, key);
        return 1;
    }
    if (key->key == SDLK_RETURN || key->key == SDLK_SPACE) {
        if (!key->repeat) {
            rkui_accept(context, key->down ? 1 : 0, NULL);
        }
        return 1;
    }
    if (!key->down) {
        return 1;
    }
    switch (key->key) {
    case SDLK_ESCAPE:
        /* The Esc that closed the calibration can still be down. */
        return key->repeat ? 1 : 0;
    case SDLK_UP:
        rkui_navigate(context, RKUI_NAV_UP, NULL);
        break;
    case SDLK_DOWN:
        rkui_navigate(context, RKUI_NAV_DOWN, NULL);
        break;
    case SDLK_LEFT:
        rkui_navigate(context, RKUI_NAV_LEFT, NULL);
        break;
    case SDLK_RIGHT:
        rkui_navigate(context, RKUI_NAV_RIGHT, NULL);
        break;
    case SDLK_TAB:
        rkui_navigate(context, (key->mod & SDL_KMOD_SHIFT) != 0 ? RKUI_NAV_PREVIOUS : RKUI_NAV_NEXT,
                      NULL);
        break;
    default:
        /* A held key of the room does its action once. */
        if (!key->repeat) {
            press_room_key(&app->room, key->key);
        }
        break;
    }
    return 1;
}

/* Gives an event of the window to the UI or the room. The UI has CSS px,
 * which are pixels of the swapchain, and SDL gives the mouse in window
 * points. Gives 0 when the room must stop. */
static int handle_event(room_app* app, SDL_Window* window, const SDL_Event* event) {
    rkui_context* context = app->ui.context;
    const float density = SDL_GetWindowPixelDensity(window);
    app->room.press_time = event->common.timestamp;
    switch (event->type) {
    case SDL_EVENT_QUIT:
        return 0;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        return handle_key(app, &event->key);
    case SDL_EVENT_MOUSE_MOTION:
        rkui_pointer_move(context, event->motion.x * density, event->motion.y * density, NULL);
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (event->button.button == SDL_BUTTON_LEFT) {
            rkui_pointer_move(context, event->button.x * density, event->button.y * density, NULL);
            rkui_pointer_button(context, RKUI_POINTER_BUTTON_PRIMARY, event->button.down ? 1 : 0,
                                NULL);
        }
        break;
    case SDL_EVENT_AUDIO_DEVICE_ADDED:
    case SDL_EVENT_AUDIO_DEVICE_REMOVED:
    case SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED:
        read_device_delay(&app->audio, &app->room);
        break;
    case SDL_EVENT_DROP_FILE:
        room_play_file(&app->room, event->drop.data);
        break;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        rkui_pointer_leave(context, NULL);
        break;
    default:
        break;
    }
    return 1;
}

/* ---- The window ---- */

/* Shows the room in a window until the window closes or Esc. */
static int run_window(room_app* app, SDL_GPUDevice* device) {
    SDL_Window* window;
    rkui_sdl3_gpu_renderer* renderer = NULL;
    Uint64 last_ticks;
    int running = 1;
    int ok = 1;
    window = SDL_CreateWindow("Rakit Audio: sound test room", WINDOW_WIDTH, WINDOW_HEIGHT,
                              SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (window == NULL || !SDL_ClaimWindowForGPUDevice(device, window) ||
        rkui_sdl3_gpu_renderer_create(device, SDL_GetGPUSwapchainTextureFormat(device, window),
                                      &renderer) != RKUI_OK) {
        SDL_Log("cannot open the window: %s", SDL_GetError());
        SDL_DestroyWindow(window);
        return 0;
    }
    if (!start_ui(&app->ui, &app->room, renderer)) {
        ok = 0;
        running = 0;
    }
    last_ticks = SDL_GetTicksNS();
    while (running && ok) {
        SDL_Event event;
        SDL_GPUCommandBuffer* command_buffer;
        SDL_GPUTexture* swapchain = NULL;
        Uint32 width = 0;
        Uint32 height = 0;
        const Uint64 ticks = SDL_GetTicksNS();
        const float delta_time = (float)(ticks - last_ticks) / (float)SDL_NS_PER_SECOND;
        last_ticks = ticks;
        while (SDL_PollEvent(&event)) {
            running = handle_event(app, window, &event) && running;
        }
        command_buffer = SDL_AcquireGPUCommandBuffer(device);
        if (!SDL_WaitAndAcquireGPUSwapchainTexture(command_buffer, window, &swapchain, &width,
                                                   &height)) {
            SDL_Log("cannot get the swapchain texture: %s", SDL_GetError());
            SDL_CancelGPUCommandBuffer(command_buffer);
            ok = 0;
            break;
        }
        if (swapchain != NULL) {
            ok = update(app, width, height, delta_time) &&
                 draw_frame(app->ui.context, renderer, command_buffer, swapchain, width, height);
        } else {
            /* A hidden window: the sound goes on. */
            room_update(&app->room, delta_time);
            SDL_Delay(10);
        }
        SDL_SubmitGPUCommandBuffer(command_buffer);
    }
    /* The context destroys its atlas textures through the renderer. */
    stop_ui(&app->ui);
    rkui_sdl3_gpu_renderer_destroy(renderer);
    SDL_ReleaseWindowFromGPUDevice(device, window);
    SDL_DestroyWindow(window);
    return ok;
}

/* ---- --screenshot ---- */

/* Saves `surface` to `file`: PNG when the name ends in ".png", else BMP. */
static int save_image(SDL_Surface* surface, const char* file) {
    const size_t length = strlen(file);
    if (length >= 4 && SDL_strcasecmp(file + length - 4, ".png") == 0) {
#if SDL_VERSION_ATLEAST(3, 4, 0)
        return SDL_SavePNG(surface, file);
#else
        SDL_SetError("PNG files need SDL 3.4 or later");
        return 0;
#endif
    }
    return SDL_SaveBMP(surface, file);
}

/* The GPU objects of a screenshot: an offscreen texture and a buffer to read
 * it back. */
typedef struct offscreen {
    SDL_GPUDevice* device;
    SDL_GPUTexture* texture;
    SDL_GPUTransferBuffer* transfer;
    rkui_sdl3_gpu_renderer* renderer;
} offscreen;

/* Draws the last update to the offscreen texture and saves it to `file`. */
static int save_frame(const offscreen* target, rkui_context* context, const char* file) {
    const Uint32 pitch = WINDOW_WIDTH * 4;
    SDL_GPUCommandBuffer* command_buffer = SDL_AcquireGPUCommandBuffer(target->device);
    SDL_GPUCopyPass* copy_pass;
    SDL_GPUTextureRegion region;
    SDL_GPUTextureTransferInfo destination;
    SDL_GPUFence* fence;
    int ok = 0;
    if (!draw_frame(context, target->renderer, command_buffer, target->texture, WINDOW_WIDTH,
                    WINDOW_HEIGHT)) {
        SDL_CancelGPUCommandBuffer(command_buffer);
        return 0;
    }
    copy_pass = SDL_BeginGPUCopyPass(command_buffer);
    SDL_zero(region);
    region.texture = target->texture;
    region.w = WINDOW_WIDTH;
    region.h = WINDOW_HEIGHT;
    region.d = 1;
    SDL_zero(destination);
    destination.transfer_buffer = target->transfer;
    SDL_DownloadFromGPUTexture(copy_pass, &region, &destination);
    SDL_EndGPUCopyPass(copy_pass);
    fence = SDL_SubmitGPUCommandBufferAndAcquireFence(command_buffer);
    if (fence != NULL) {
        void* pixels;
        SDL_WaitForGPUFences(target->device, true, &fence, 1);
        SDL_ReleaseGPUFence(target->device, fence);
        pixels = SDL_MapGPUTransferBuffer(target->device, target->transfer, false);
        if (pixels != NULL) {
            /* The bytes are R, G, B, A in memory. */
            SDL_Surface* surface = SDL_CreateSurfaceFrom(
                WINDOW_WIDTH, WINDOW_HEIGHT, SDL_PIXELFORMAT_RGBA32, pixels, (int)pitch);
            ok = surface != NULL && save_image(surface, file);
            SDL_DestroySurface(surface);
            SDL_UnmapGPUTransferBuffer(target->device, target->transfer);
        }
    }
    if (!ok) {
        SDL_Log("cannot save %s: %s", file, SDL_GetError());
    }
    return ok;
}

/* Reads a number of a step. Gives 0 when the text is not a number. */
static int read_number(const char* text, float* out) {
    char* end = NULL;
    const double value = SDL_strtod(text, &end);
    if (end == text || *end != '\0') {
        return 0;
    }
    *out = (float)value;
    return 1;
}

/* Runs the room for `seconds` of real time. */
static int wait_real_time(room_app* app, float seconds) {
    const Uint64 end = SDL_GetTicksNS() + (Uint64)((double)seconds * (double)SDL_NS_PER_SECOND);
    int ok = 1;
    while (ok && SDL_GetTicksNS() < end) {
        SDL_DelayNS(FRAME_NS);
        ok = update(app, WINDOW_WIDTH, WINDOW_HEIGHT, 1.0f / 60.0f);
    }
    return ok;
}

/* Runs the steps of --screenshot. Gives the index of the first step that is
 * not valid or fails, or `count` when all ran. */
static int run_steps(room_app* app, char** steps, int count) {
    int index = 0;
    while (index < count) {
        const char* step = steps[index];
        const int arguments = count - index - 1;
        float x = 0.0f;
        float y = 0.0f;
        int ok = 0;
        int used = 2;
        app->room.press_time = SDL_GetTicksNS();
        if (strcmp(step, "key") == 0) {
            ok = arguments >= 1 && SDL_strlen(steps[index + 1]) == 1 &&
                 press_room_key(&app->room, SDL_GetKeyFromName(steps[index + 1]));
        } else if (strcmp(step, "click") == 0) {
            used = 3;
            ok = arguments >= 2 && read_number(steps[index + 1], &x) &&
                 read_number(steps[index + 2], &y) &&
                 rkui_pointer_move(app->ui.context, x, y, NULL) == RKUI_OK &&
                 rkui_pointer_button(app->ui.context, RKUI_POINTER_BUTTON_PRIMARY, 1, NULL) ==
                     RKUI_OK &&
                 update(app, WINDOW_WIDTH, WINDOW_HEIGHT, 0.0f) &&
                 rkui_pointer_button(app->ui.context, RKUI_POINTER_BUTTON_PRIMARY, 0, NULL) ==
                     RKUI_OK;
        } else if (strcmp(step, "wait") == 0) {
            ok = arguments >= 1 && read_number(steps[index + 1], &x) && x >= 0.0f && x <= 60.0f &&
                 wait_real_time(app, x);
        } else if (strcmp(step, "file") == 0) {
            ok = arguments >= 1;
            if (ok) {
                room_play_file(&app->room, steps[index + 1]);
            }
        }
        if (!ok || !update(app, WINDOW_WIDTH, WINDOW_HEIGHT, 0.0f)) {
            return index;
        }
        index += used;
    }
    return count;
}

/* Runs the steps with no window and saves the last frame to `file`. */
static int save_screenshot(room_app* app, SDL_GPUDevice* device, const char* file, char** steps,
                           int count) {
    const SDL_GPUTextureFormat format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    SDL_GPUTextureCreateInfo texture_info;
    SDL_GPUTransferBufferCreateInfo transfer_info;
    offscreen target;
    int ok = 0;
    int failed;
    SDL_zero(target);
    target.device = device;
    SDL_zero(texture_info);
    texture_info.type = SDL_GPU_TEXTURETYPE_2D;
    texture_info.format = format;
    texture_info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
    texture_info.width = WINDOW_WIDTH;
    texture_info.height = WINDOW_HEIGHT;
    texture_info.layer_count_or_depth = 1;
    texture_info.num_levels = 1;
    target.texture = SDL_CreateGPUTexture(device, &texture_info);
    SDL_zero(transfer_info);
    transfer_info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
    transfer_info.size = WINDOW_WIDTH * 4 * WINDOW_HEIGHT;
    target.transfer = SDL_CreateGPUTransferBuffer(device, &transfer_info);
    if (target.texture == NULL || target.transfer == NULL ||
        rkui_sdl3_gpu_renderer_create(device, format, &target.renderer) != RKUI_OK) {
        SDL_Log("cannot make the GPU objects: %s", SDL_GetError());
        goto done;
    }
    if (!start_ui(&app->ui, &app->room, target.renderer) ||
        !update(app, WINDOW_WIDTH, WINDOW_HEIGHT, 0.0f)) {
        goto done;
    }
    failed = run_steps(app, steps, count);
    if (failed != count) {
        SDL_Log("the step \"%s\" is not valid or fails", steps[failed]);
        goto done;
    }
    ok = save_frame(&target, app->ui.context, file);
done:
    stop_ui(&app->ui);
    rkui_sdl3_gpu_renderer_destroy(target.renderer);
    SDL_ReleaseGPUTransferBuffer(device, target.transfer);
    SDL_ReleaseGPUTexture(device, target.texture);
    return ok;
}

/* ---- --auto ---- */

typedef enum auto_kind {
    /* An action of a key of the room. */
    AUTO_ACTION,
    /* A click on the middle of a control. */
    AUTO_CLICK,
    /* The focus moves to the next control, and Enter presses it. */
    AUTO_NEXT,
    /* The output must be mono: the same level on both sides. */
    AUTO_CHECK_MONO,
    /* A press of the control at the time of the last beat, or a little after
     * it. */
    AUTO_PRESS_BEAT,
    /* The player must hear the section `control` of the music. */
    AUTO_CHECK_MUSIC,
    /* The player holds `control` while the calibration opens and closes, and
     * moves the pointer: the control stays silent and does nothing. */
    AUTO_HOLD,
    /* The keys of the calibration, with the focus on the card. */
    AUTO_CALIBRATION_KEYS,
    /* The file of the Files tab plays, and its length is exact. */
    AUTO_CHECK_FILE
} auto_kind;

/* The tour of --auto: the steps in the order of their times from the start.
 * The clicks and the focus moves use the page as a player does, and must play
 * the sounds that room.css gives to the control. */
static const struct {
    Uint32 at_ms;
    auto_kind kind;
    room_action action;
    /* The id of the control, also for AUTO_NEXT, or the name of a section. */
    const char* control;
    /* The names of the sounds of the control, in their order. */
    const char* sounds;
} auto_steps[] = {
    {100, AUTO_NEXT, 0, "tab-sounds", "ui_move ui_press"},
    {150, AUTO_NEXT, 0, "tab-music", "ui_move ui_press"},
    {200, AUTO_CLICK, 0, "tab-sounds", "ui_hover ui_press"},
    {250, AUTO_CLICK, 0, "music", "ui_hover ui_press"},
    {600, AUTO_ACTION, ROOM_TOGGLE_WALK, NULL, NULL},
    {1800, AUTO_CLICK, 0, "grass", "ui_hover ui_press"},
    /* Enter does nothing on a range. */
    {2100, AUTO_NEXT, 0, "walk-speed", "ui_move"},
    {2400, AUTO_CLICK, 0, "walk-speed", "ui_tick"},
    {2500, AUTO_ACTION, ROOM_WALK_FASTER, NULL, NULL},
    {2600, AUTO_ACTION, ROOM_WALK_FASTER, NULL, NULL},
    {2700, AUTO_CLICK, 0, "music-volume", "ui_tick"},
    {2800, AUTO_CLICK, 0, "game-volume", "ui_tick"},
    {2900, AUTO_CLICK, 0, "ui-volume", "ui_tick"},
    {3000, AUTO_ACTION, ROOM_TOGGLE_MOVE, NULL, NULL},
    {3400, AUTO_ACTION, ROOM_FLY_FASTER, NULL, NULL},
    {3600, AUTO_ACTION, ROOM_PATH_SMALLER, NULL, NULL},
    {4000, AUTO_ACTION, ROOM_TOGGLE_HALL, NULL, NULL},
    {4400, AUTO_ACTION, ROOM_PLAY_LINE, NULL, NULL},
    /* The drone flies and the hall echoes, so the two sides differ without
     * mono. */
    {6000, AUTO_CLICK, 0, "mono", "ui_press ui_toggle"},
    {7000, AUTO_CHECK_MONO, 0, NULL, NULL},
    {7200, AUTO_ACTION, ROOM_TOGGLE_MONO, NULL, NULL},
    {9000, AUTO_CLICK, 0, "pause", "ui_press ui_toggle"},
    /* The controls sound in the pause too. */
    {9500, AUTO_CLICK, 0, "stone", "ui_hover ui_press"},
    {10000, AUTO_ACTION, ROOM_TOGGLE_PAUSE, NULL, NULL},
    {10800, AUTO_ACTION, ROOM_TOGGLE_HALL, NULL, NULL},
    {11000, AUTO_ACTION, ROOM_TOGGLE_MOVE, NULL, NULL},
    {11200, AUTO_ACTION, ROOM_TOGGLE_WALK, NULL, NULL},
    {11400, AUTO_ACTION, ROOM_TOGGLE_MUSIC, NULL, NULL},
    {11500, AUTO_HOLD, 0, "pause", ""},
    /* The Music tab. */
    {11600, AUTO_CLICK, 0, "tab-music", "ui_hover ui_press"},
    {11700, AUTO_CLICK, 0, "battle", "ui_hover ui_press"},
    {11750, AUTO_ACTION, ROOM_MORE_INTENSITY, NULL, NULL},
    {11800, AUTO_CLICK, 0, "intensity", "ui_tick"},
    {12700, AUTO_CHECK_MUSIC, 0, "battle", NULL},
    {12800, AUTO_PRESS_BEAT, 0, "card", "ui_hover beat_press"},
    {12850, AUTO_CALIBRATION_KEYS, 0, "card", "beat_press beat_press"},
    {12900, AUTO_HOLD, 0, "intensity", ""},
    {12950, AUTO_HOLD, 0, "calibrate", ""},
    /* The calibration, with taps that are all 60 ms after the beat. */
    {13000, AUTO_CLICK, 0, "calibrate", "ui_hover ui_press"},
    {14000, AUTO_PRESS_BEAT, 0, "tap", "ui_hover beat_press"},
    {14050, AUTO_PRESS_BEAT, 0, "tap", "beat_press"},
    {14100, AUTO_PRESS_BEAT, 0, "tap", "beat_press"},
    {14150, AUTO_PRESS_BEAT, 0, "tap", "beat_press"},
    {14200, AUTO_PRESS_BEAT, 0, "tap", "beat_press"},
    {14250, AUTO_PRESS_BEAT, 0, "tap", "beat_press"},
    {14300, AUTO_PRESS_BEAT, 0, "tap", "beat_press"},
    {14350, AUTO_PRESS_BEAT, 0, "tap", "beat_press"},
    {14500, AUTO_CLICK, 0, "close-calibration", "ui_hover ui_press"},
    {15500, AUTO_CHECK_MUSIC, 0, "battle", NULL},
    {15600, AUTO_ACTION, ROOM_MUSIC_VICTORY, NULL, NULL},
    {18000, AUTO_CHECK_MUSIC, 0, "victory", NULL},
    {18100, AUTO_CLICK, 0, "stop", "ui_hover ui_press"},
    /* The Files tab. */
    {18300, AUTO_CLICK, 0, "tab-files", "ui_hover ui_press"},
    {18400, AUTO_CLICK, 0, "file", "ui_hover ui_press"},
    {19400, AUTO_CHECK_FILE, 0, NULL, NULL},
    {19500, AUTO_CLICK, 0, "file", "ui_press"},
};
#define AUTO_END_MS 20000u
/* How late the taps of the calibration are, and how far the correction can be
 * from it, in seconds. */
#define AUTO_TAP_DELAY 0.06
#define AUTO_TAP_ERROR 0.02

/* Moves the pointer to the element `id`, `part` of its width from its left. */
static int point_at(const ui_host* ui, const char* id, float part) {
    rkui_element element = 0;
    rkui_element_layout layout;
    SDL_zero(layout);
    layout.struct_size = sizeof(layout);
    return rkui_document_find_element_by_id(ui->context, ui->document, id, strlen(id), &element) ==
               RKUI_OK &&
           rkui_element_get_layout(ui->context, element, &layout) == RKUI_OK &&
           rkui_pointer_move(ui->context, layout.border_box.x + layout.border_box.width * part,
                             layout.border_box.y + layout.border_box.height / 2.0f,
                             NULL) == RKUI_OK;
}

/* Clicks the middle of the element `id`. */
static int click_element(const ui_host* ui, const char* id) {
    return point_at(ui, id, 0.5f) &&
           rkui_pointer_button(ui->context, RKUI_POINTER_BUTTON_PRIMARY, 1, NULL) == RKUI_OK &&
           rkui_pointer_button(ui->context, RKUI_POINTER_BUTTON_PRIMARY, 0, NULL) == RKUI_OK;
}

/* Moves the focus to the next control and presses it. */
static int press_next_control(const ui_host* ui) {
    return rkui_navigate(ui->context, RKUI_NAV_NEXT, NULL) == RKUI_OK &&
           rkui_accept(ui->context, 1, NULL) == RKUI_OK &&
           rkui_accept(ui->context, 0, NULL) == RKUI_OK;
}

/* Tells if all UI sounds that play now are on the bus "ui", and if there is
 * one: a UI sound on a bus under "game" would wait in the pause. */
static int ui_sounds_on_their_bus(rkau_context* audio) {
    rkau_debug_voice voices[16];
    uint32_t count = 0;
    uint32_t index;
    int found = 0;
    SDL_zeroa(voices);
    voices[0].struct_size = sizeof(voices[0]);
    if (rkau_debug_get_voices(audio, voices, SDL_arraysize(voices), &count) != RKAU_OK) {
        return 0;
    }
    for (index = 0; index < count && index < SDL_arraysize(voices); ++index) {
        const rkau_debug_voice* voice = &voices[index];
        if (voice->event_name_length < 3 || memcmp(voice->event_name, "ui_", 3) != 0) {
            continue;
        }
        if (voice->bus_name_length != 2 || memcmp(voice->bus_name, "ui", 2) != 0) {
            return 0;
        }
        found = 1;
    }
    return found;
}

/* Tells if each bus with a volume range has the player volume of the middle of
 * its range, and the other buses have the volume of the mix. */
static int volumes_are_set(rkau_context* audio) {
    static const struct {
        const char* bus;
        float volume;
    } expected[] = {{"music", 0.25f}, {"game", 0.25f},  {"ui", 0.25f},
                    {"steps", 1.0f},  {"dialog", 1.0f}, {"master", 1.0f}};
    size_t index;
    for (index = 0; index < SDL_arraysize(expected); ++index) {
        rkau_debug_bus_levels levels;
        rkau_bus_id bus = 0;
        SDL_zero(levels);
        levels.struct_size = sizeof(levels);
        if (rkau_bus_find(audio, expected[index].bus, strlen(expected[index].bus), &bus) !=
                RKAU_OK ||
            rkau_debug_get_bus_levels(audio, bus, &levels) != RKAU_OK ||
            levels.player_volume != expected[index].volume) {
            SDL_Log("--auto failed: the bus \"%s\" has the player volume %.3f, not %.3f",
                    expected[index].bus, (double)levels.player_volume,
                    (double)expected[index].volume);
            return 0;
        }
    }
    return 1;
}

/* Tells if the output plays, with the same level on the two sides. */
static int output_is_mono(rkau_context* audio) {
    rkau_debug_bus_levels levels;
    rkau_bus_id master = 0;
    SDL_zero(levels);
    levels.struct_size = sizeof(levels);
    return rkau_bus_find(audio, "master", 6, &master) == RKAU_OK &&
           rkau_debug_get_bus_levels(audio, master, &levels) == RKAU_OK && levels.peak[0] > 0.0f &&
           levels.peak[0] == levels.peak[1] && levels.rms[0] == levels.rms[1];
}

/* Sets the time of the next press to the last beat that the player heard, and
 * `delay` seconds after it. The renders of a busy machine are not even, so the
 * beat at the new time can be a little different: ask again there. */
static void aim_at_beat(room_app* app, double delay) {
    const Uint64 now = SDL_GetTicksNS();
    rkau_music_beat beat;
    int round;
    SDL_zero(beat);
    beat.struct_size = sizeof(beat);
    app->room.press_time = now;
    for (round = 0; round < 4; ++round) {
        double since_beat;
        if (rkau_music_get_beat(app->audio.context, app->room.press_time, &beat) != RKAU_OK ||
            beat.is_playing == 0) {
            return;
        }
        since_beat =
            round == 0 ? (double)beat.beat_fraction * 60.0 / beat.bpm : beat.seconds_from_beat;
        app->room.press_time += (Uint64)(Sint64)((delay - since_beat) * (double)SDL_NS_PER_SECOND);
    }
}

/* Presses the card or the tap button on the beat, and tells if the room
 * judged the press right. */
static int press_on_beat(room_app* app, const char* control) {
    const music_tab* tab = &app->room.tab;
    const int32_t taps = tab->tap_count;
    const bool tapping = tab->calibrating;
    aim_at_beat(app, tapping ? AUTO_TAP_DELAY : 0.0);
    if (!click_element(&app->ui, control)) {
        SDL_Log("--auto failed: cannot use the control %s", control);
        return 0;
    }
    if (!tapping && strcmp(tab->verdict, "Perfect!") != 0) {
        SDL_Log("--auto failed: a card on the beat is \"%s\", %s", tab->verdict, tab->timing_text);
        return 0;
    }
    if (tapping && tab->tap_count != taps + 1) {
        SDL_Log("--auto failed: the calibration has %d taps, not %d", (int)tab->tap_count,
                (int)taps + 1);
        return 0;
    }
    if (tab->calibrated && SDL_fabs(tab->correction - AUTO_TAP_DELAY) > AUTO_TAP_ERROR) {
        SDL_Log("--auto failed: the calibration found %s", tab->correction_text);
        return 0;
    }
    return 1;
}

/* Runs an update of the tour that takes no time. */
static int update_now(room_app* app) {
    return update(app, WINDOW_WIDTH, WINDOW_HEIGHT, 0.0f);
}

/* Holds `control` while the calibration opens and closes. */
static int hold_control(room_app* app, const char* control) {
    rkui_context* context = app->ui.context;
    const music_tab* tab = &app->room.tab;
    const double intensity = tab->intensity;
    const bool paused = app->room.paused;
    int ok = point_at(&app->ui, control, 0.5f) &&
             rkui_pointer_button(context, RKUI_POINTER_BUTTON_PRIMARY, 1, NULL) == RKUI_OK &&
             update_now(app);
    app->room.ui_sounds[0] = '\0';
    room_do(&app->room, ROOM_TOGGLE_CALIBRATION);
    /* The middle of the page is a control of the dialog, so move elsewhere. */
    ok = ok && update_now(app) && rkui_pointer_move(context, 300.0f, 10.0f, NULL) == RKUI_OK &&
         update_now(app) && update_now(app) && tab->calibrating;
    if (tab->calibrating) {
        room_do(&app->room, ROOM_TOGGLE_CALIBRATION);
    }
    ok = ok && update_now(app) &&
         rkui_pointer_button(context, RKUI_POINTER_BUTTON_PRIMARY, 0, NULL) == RKUI_OK &&
         update_now(app) && !tab->calibrating && tab->intensity == intensity &&
         app->room.paused == paused;
    if (!ok) {
        SDL_Log("--auto failed: the held control %s worked under the calibration", control);
    }
    return ok;
}

/* Gives a key to the room as the window does. Gives 0 when the room quits. */
static int send_key(room_app* app, SDL_Keycode code, bool down, bool repeat) {
    SDL_KeyboardEvent key;
    SDL_zero(key);
    key.key = code;
    key.down = down;
    key.repeat = repeat;
    return handle_key(app, &key) && update_now(app);
}

/* The card has the focus, and Space is down while the calibration opens. In it,
 * Tab does nothing and Esc closes only the calibration, also when the player
 * holds the key. Then the next Space plays the card. */
static int use_calibration_keys(room_app* app) {
    const music_tab* tab = &app->room.tab;
    const uint32_t hits = tab->hit_count;
    const int ok = send_key(app, SDLK_SPACE, true, false) && send_key(app, SDLK_K, true, false) &&
                   tab->calibrating && send_key(app, SDLK_SPACE, false, false) &&
                   send_key(app, SDLK_TAB, true, false) && tab->calibrating &&
                   send_key(app, SDLK_ESCAPE, true, false) && !tab->calibrating &&
                   send_key(app, SDLK_ESCAPE, true, true) &&
                   send_key(app, SDLK_SPACE, true, false) &&
                   send_key(app, SDLK_SPACE, false, false) && tab->hit_count == hits + 2;
    if (!ok) {
        SDL_Log("--auto failed: the keys of the calibration do not work");
    }
    return ok;
}

/* Tells if the file of the Files tab plays, with a position inside its exact
 * length. */
static int file_plays(const files_tab* tab) {
    if (!tab->playing || tab->length_kind != RKAU_LENGTH_EXACT || tab->position <= 0.0 ||
        tab->position >= tab->length) {
        SDL_Log("--auto failed: the file %s is at %s %s", tab->path, tab->time_text,
                tab->length_text);
        return 0;
    }
    return 1;
}

/* Tells if the control played its sounds. */
static int played_sounds(const room_app* app, size_t step) {
    if (strcmp(app->room.ui_sounds, auto_steps[step].sounds) != 0) {
        SDL_Log("--auto failed: the control %s played \"%s\", not \"%s\"", auto_steps[step].control,
                app->room.ui_sounds, auto_steps[step].sounds);
        return 0;
    }
    return 1;
}

/* Runs a step of the tour. Gives 0 when a control does not work or does not
 * play its sounds. */
static int run_auto_step(room_app* app, size_t step) {
    const char* control = auto_steps[step].control;
    if (auto_steps[step].kind == AUTO_ACTION) {
        room_do(&app->room, auto_steps[step].action);
        return 1;
    }
    if (auto_steps[step].kind == AUTO_CHECK_MONO) {
        if (!output_is_mono(app->audio.context)) {
            SDL_Log("--auto failed: the mono output is silent, or its two sides differ");
            return 0;
        }
        return 1;
    }
    if (auto_steps[step].kind == AUTO_CHECK_MUSIC) {
        if (strcmp(app->room.tab.section, control) != 0) {
            SDL_Log("--auto failed: the music is in the section \"%s\", not \"%s\"",
                    app->room.tab.section, control);
            return 0;
        }
        return 1;
    }
    if (auto_steps[step].kind == AUTO_CHECK_FILE) {
        return file_plays(&app->room.files);
    }
    app->room.ui_sounds[0] = '\0';
    if (auto_steps[step].kind == AUTO_HOLD) {
        return hold_control(app, control) && played_sounds(app, step);
    }
    if (auto_steps[step].kind == AUTO_CALIBRATION_KEYS) {
        return use_calibration_keys(app) && played_sounds(app, step);
    }
    if (auto_steps[step].kind == AUTO_PRESS_BEAT) {
        return press_on_beat(app, control) && played_sounds(app, step);
    }
    if (!(auto_steps[step].kind == AUTO_CLICK ? click_element(&app->ui, control)
                                              : press_next_control(&app->ui))) {
        SDL_Log("--auto failed: cannot use the control %s", control);
        return 0;
    }
    if (!played_sounds(app, step)) {
        return 0;
    }
    if (!ui_sounds_on_their_bus(app->audio.context)) {
        SDL_Log("--auto failed: the sounds of the control %s are not on the bus \"ui\"", control);
        return 0;
    }
    return 1;
}

/* Runs the tour with the UI but no window: the UI loads, binds and lays out
 * the page in each frame, with no glyphs and no draw. A frame runs one step
 * at most, so that the steps keep their order and their updates on a slow
 * machine too. */
static int run_auto(room_app* app) {
    size_t next_step = 0;
    /* The first update gives the page its styles and its boxes. */
    int ok = start_ui(&app->ui, &app->room, NULL) &&
             update(app, WINDOW_WIDTH, WINDOW_HEIGHT, 1.0f / 60.0f);
    const Uint64 start = SDL_GetTicksNS();
    while (ok) {
        const Uint32 elapsed_ms = (Uint32)((SDL_GetTicksNS() - start) / SDL_NS_PER_MS);
        if (next_step < SDL_arraysize(auto_steps)) {
            if (elapsed_ms >= auto_steps[next_step].at_ms) {
                if (!run_auto_step(app, next_step)) {
                    ok = 0;
                    break;
                }
                ++next_step;
            }
        } else if (elapsed_ms >= AUTO_END_MS) {
            break;
        }
        SDL_DelayNS(FRAME_NS);
        ok = update(app, WINDOW_WIDTH, WINDOW_HEIGHT, 1.0f / 60.0f);
        /* The draw list of the frame, as a window would draw it. */
        if (ok) {
            rkui_draw_list draw_list;
            SDL_zero(draw_list);
            draw_list.struct_size = sizeof(draw_list);
            ok = rkui_render(app->ui.context, &draw_list) == RKUI_OK;
        }
    }
    stop_ui(&app->ui);
    if (ok && app->room.subtitles_shown != ROOM_DIALOG_REGIONS) {
        SDL_Log("--auto failed: the dialog line showed %d of its %d subtitles",
                app->room.subtitles_shown, ROOM_DIALOG_REGIONS);
        ok = 0;
    }
    ok = ok && volumes_are_set(app->audio.context);
    return ok;
}

/* ---- main ---- */

int main(int argc, char** argv) {
    const char* screenshot = NULL;
    int automatic = 0;
    SDL_GPUDevice* device = NULL;
    room_app app;
    int ok = 0;
    if (argc == 2 && strcmp(argv[1], "--auto") == 0) {
        automatic = 1;
    } else if (argc >= 3 && strcmp(argv[1], "--screenshot") == 0) {
        screenshot = argv[2];
    } else if (argc != 1) {
        SDL_Log("usage: %s [--auto | --screenshot FILE [STEP]...]", argv[0]);
        return 2;
    }
    /* --auto needs no window and no GPU. The GPU device needs the video
     * subsystem, also with no window. */
    if (!SDL_Init(automatic ? SDL_INIT_AUDIO : SDL_INIT_AUDIO | SDL_INIT_VIDEO)) {
        SDL_Log("cannot start SDL: %s", SDL_GetError());
        return 1;
    }
    SDL_zero(app);
    app.room.log = log_line;
    if (!automatic) {
        device =
            SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_MSL, false, NULL);
        if (device == NULL) {
            SDL_Log("cannot make the GPU device: %s", SDL_GetError());
            SDL_Quit();
            return 1;
        }
    }
    if (start_audio(&app.audio, &app.room)) {
        if (automatic) {
            ok = run_auto(&app);
        } else if (screenshot != NULL) {
            ok = save_screenshot(&app, device, screenshot, argv + 3, argc - 3);
        } else {
            ok = run_window(&app, device);
        }
    }
    if (app.room.failures != 0) {
        SDL_Log("%d calls failed", app.room.failures);
        ok = 0;
    }
    if (automatic && (app.room.file_problems != 0 || app.audio.counted.failed_loads != 0)) {
        SDL_Log("--auto failed: %d errors or warnings in files, %d files not read",
                app.room.file_problems, app.audio.counted.failed_loads);
        ok = 0;
    }
    stop_audio(&app.audio);
    SDL_DestroyGPUDevice(device);
    SDL_Quit();
    return ok ? 0 : 1;
}
