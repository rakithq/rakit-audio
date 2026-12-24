/* The example of docs/c-api.md: a game that uses all parts of the C API,
 * with no audio device. It renders 3 seconds of its sound into a WAV file,
 * as a test or a tool can do:
 *
 *   guide DATA_FOLDER OUTPUT.wav
 *
 * DATA_FOLDER has events.toml, mix.toml and the sounds. The program exits
 * with 1 when a call fails or a file has a warning or an error. */
#include "heap_allocator.h"
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_audio_desktop.h"

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* doc-part: check */
/* The failed calls and the diagnostics. */
static int problems = 0;

static void check(rkau_result result, const char* call) {
    if (result != RKAU_OK) {
        fprintf(stderr, "%s failed with %d\n", call, (int)result);
        ++problems;
    }
}

/* Finds a name with a find function of the C API, and checks the result. */
#define FIND(function, context, name, out) check(function(context, name, strlen(name), out), name)
/* doc-part-end */

/* doc-part: diagnostics */
static void on_diagnostic(void* user_data, const rkau_diagnostic* diagnostic) {
    (void)user_data;
    const char* severity = diagnostic->severity == RKAU_SEVERITY_ERROR ? "error" : "warning";
    fprintf(stderr, "%.*s:%u:%u: %s: %.*s\n", (int)diagnostic->file_length, diagnostic->file,
            diagnostic->line, diagnostic->column, severity, (int)diagnostic->message_length,
            diagnostic->message);
    ++problems;
}
/* doc-part-end */

/* doc-part: notifications */
static void on_notification(void* user_data, const rkau_notification* notification) {
    int* ended = user_data;
    /* A newer header can have more fields than the library: read only the
     * fields that struct_size covers. */
    const size_t marker_fields =
        offsetof(rkau_notification, marker_name_length) + sizeof(notification->marker_name_length);
    if (notification->type == RKAU_NOTIFICATION_ENDED) {
        ++*ended;
    } else if (notification->type == RKAU_NOTIFICATION_MARKER &&
               notification->struct_size >= marker_fields) {
        printf("subtitle: %.*s\n", (int)notification->marker_name_length,
               notification->marker_name);
    }
}
/* doc-part-end */

/* doc-part: streams */
/* A stream interface on the C standard library. It reads each block at once
 * and completes the read inside `read`. A game with a thread for file reads
 * gives the read to that thread, which calls rkau_stream_read_complete. */
typedef struct stdio_streams {
    const char* folder;
} stdio_streams;

static rkau_result stream_open(void* user_data, const char* path, size_t path_length,
                               void** out_stream, uint64_t* out_size) {
    const stdio_streams* streams = user_data;
    char full_path[1024];
    int length =
        snprintf(full_path, sizeof(full_path), "%s/%.*s", streams->folder, (int)path_length, path);
    if (length < 0 || (size_t)length >= sizeof(full_path)) {
        return RKAU_ERROR_FILE_READ;
    }
    FILE* file = fopen(full_path, "rb");
    if (file == NULL) {
        return RKAU_ERROR_FILE_READ;
    }
    long size = -1;
    if (fseek(file, 0, SEEK_END) == 0) {
        size = ftell(file);
    }
    if (size < 0) {
        fclose(file);
        return RKAU_ERROR_FILE_READ;
    }
    *out_stream = file;
    *out_size = (uint64_t)size;
    return RKAU_OK;
}

static rkau_result stream_read(void* user_data, void* stream, uint64_t offset, void* buffer,
                               size_t size, rkau_stream_request* request) {
    (void)user_data;
    FILE* file = stream;
    size_t done = 0;
    rkau_result result = RKAU_ERROR_FILE_READ;
    if (offset <= (uint64_t)LONG_MAX && fseek(file, (long)offset, SEEK_SET) == 0) {
        done = fread(buffer, 1, size, file);
        result = done == size ? RKAU_OK : RKAU_ERROR_FILE_READ;
    }
    rkau_stream_read_complete(request, result, done);
    return RKAU_OK;
}

static void stream_close(void* user_data, void* stream) {
    (void)user_data;
    fclose(stream);
}
/* doc-part-end */

/* doc-part: volume */
/* Sets the volume of a bus from a slider of the settings screen, which goes
 * from 0 to 1. The square of the position makes the steps of the slider sound
 * more even: the middle is 12 dB quieter. */
static void set_player_volume(rkau_context* context, rkau_bus_id bus, float slider) {
    check(rkau_bus_set_volume(context, bus, slider * slider), "rkau_bus_set_volume");
}
/* doc-part-end */

/* doc-part: mono */
/* Turns the mono output on or off, from a switch of the settings screen. */
static void set_mono_output(rkau_context* context, bool mono) {
    check(rkau_context_set_mono(context, mono ? 1 : 0), "rkau_context_set_mono");
}
/* doc-part-end */

/* doc-part: beat */
/* True when the player pressed a button on the beat: at most 80 ms before or
 * after it. `press_time` is the time of the input event. */
static bool is_on_beat(const rkau_context* context, uint64_t press_time) {
    rkau_music_beat beat;
    memset(&beat, 0, sizeof(beat));
    beat.struct_size = sizeof(beat);
    check(rkau_music_get_beat(context, press_time, &beat), "rkau_music_get_beat");
    return beat.is_playing != 0 && fabs(beat.seconds_from_beat) <= 0.08;
}
/* doc-part-end */

/* doc-part: calibration */
static int compare_seconds(const void* first, const void* second) {
    const double a = *(const double*)first;
    const double b = *(const double*)second;
    return (a > b) - (a < b);
}

/* Gives the output delay after the test: `delay` is the one during the test,
 * and `presses` has the seconds_from_beat of each press. */
static float corrected_delay(float delay, double* presses, size_t count) {
    qsort(presses, count, sizeof(presses[0]), compare_seconds);
    const float corrected = delay + (float)presses[count / 2];
    return fminf(fmaxf(corrected, 0.0f), RKAU_MAX_OUTPUT_DELAY);
}
/* doc-part-end */

/* doc-part: debug */
static void print_debug(const rkau_context* context, rkau_bus_id master) {
    rkau_debug_render_times times;
    memset(&times, 0, sizeof(times));
    times.struct_size = sizeof(times);
    check(rkau_debug_get_render_times(context, &times), "rkau_debug_get_render_times");
    printf("render: %u calls in 100 ms, %.1f us on average, load %.3f\n", times.window_calls,
           (double)times.average_microseconds, (double)times.average_load);

    rkau_debug_voice voices[16];
    memset(voices, 0, sizeof(voices));
    voices[0].struct_size = sizeof(voices[0]);
    uint32_t count = 0;
    check(rkau_debug_get_voices(context, voices, 16, &count), "rkau_debug_get_voices");
    for (uint32_t i = 0; i < count && i < 16; ++i) {
        printf("voice: %.*s on %.*s at %.1f dB\n", (int)voices[i].event_name_length,
               voices[i].event_name, (int)voices[i].bus_name_length, voices[i].bus_name,
               (double)voices[i].loudness_db);
    }

    rkau_debug_bus_levels levels;
    memset(&levels, 0, sizeof(levels));
    levels.struct_size = sizeof(levels);
    check(rkau_debug_get_bus_levels(context, master, &levels), "rkau_debug_get_bus_levels");
    printf("master: peak %.3f, rms %.3f\n", (double)levels.peak[0], (double)levels.rms[0]);

    uint64_t bytes = 0;
    for (rkau_memory_tag tag = RKAU_MEMORY_TAG_CONTEXT; tag <= RKAU_MEMORY_TAG_PLUGIN; ++tag) {
        rkau_debug_memory memory;
        memset(&memory, 0, sizeof(memory));
        memory.struct_size = sizeof(memory);
        check(rkau_debug_get_memory(context, tag, &memory), "rkau_debug_get_memory");
        bytes += memory.current_bytes;
    }
    printf("memory: %llu KiB\n", (unsigned long long)(bytes / 1024u));

    rkau_debug_pool_use instances;
    memset(&instances, 0, sizeof(instances));
    instances.struct_size = sizeof(instances);
    check(rkau_debug_get_pool(context, RKAU_DEBUG_POOL_INSTANCES, &instances),
          "rkau_debug_get_pool");
    printf("instances: %u of %u, at most %u\n", instances.used, instances.size,
           instances.peak_used);

    rkau_debug_counters counters;
    memset(&counters, 0, sizeof(counters));
    counters.struct_size = sizeof(counters);
    check(rkau_debug_get_counters(context, &counters), "rkau_debug_get_counters");
    if (counters.stream_underruns != 0 || counters.dropped_markers != 0) {
        printf("underruns: %llu, dropped markers: %llu\n",
               (unsigned long long)counters.stream_underruns,
               (unsigned long long)counters.dropped_markers);
    }
}
/* doc-part-end */

int main(int argc, char** argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: guide DATA_FOLDER OUTPUT.wav\n");
        return 2;
    }
    const char* folder = argv[1];
    const char* output = argv[2];

    /* doc-part: version */
    if (RKAU_VERSION_GET_MAJOR(rkau_get_version()) != RKAU_VERSION_MAJOR ||
        RKAU_VERSION_GET_MINOR(rkau_get_version()) != RKAU_VERSION_MINOR) {
        fprintf(stderr, "the library is not the version of the header\n");
        return 1;
    }
    /* doc-part-end */

    /* doc-part: files */
    rkau_desktop_files* files = NULL;
    rkau_desktop_watch* watch = NULL;
    check(rkau_desktop_files_create(folder, strlen(folder), &files), "rkau_desktop_files_create");
    check(rkau_desktop_watch_create(files, &watch), "rkau_desktop_watch_create");
    /* doc-part-end */
    if (problems != 0) {
        return 1;
    }

    /* doc-part: create */
    int ended = 0;
    stdio_streams streams = {folder};
    rkau_context_desc desc;
    memset(&desc, 0, sizeof(desc));
    desc.struct_size = sizeof(desc);
    desc.version = RKAU_VERSION;
    desc.sample_rate = 48000;
    desc.channel_count = 2;
    desc.allocator.allocate = heap_allocate;
    desc.allocator.deallocate = heap_deallocate;
    rkau_desktop_watch_get_interface(watch, &desc.files);
    desc.diagnostics.report = on_diagnostic;
    desc.notifications.user_data = &ended;
    desc.notifications.notify = on_notification;
    desc.streams.user_data = &streams;
    desc.streams.open = stream_open;
    desc.streams.read = stream_read;
    desc.streams.close = stream_close;
    desc.max_voices = 32;
    desc.random_seed = 7;
    check(rkau_desktop_clock_get(&desc.clock), "rkau_desktop_clock_get");

    rkau_context* context = NULL;
    check(rkau_context_create(&desc, &context), "rkau_context_create");
    /* doc-part-end */
    if (context == NULL) {
        rkau_desktop_watch_destroy(watch);
        rkau_desktop_files_destroy(files);
        return 1;
    }

    /* doc-part: load */
    check(rkau_mix_load(context, "mix.toml", 8), "rkau_mix_load");
    check(rkau_event_file_load(context, "events.toml", 11), "rkau_event_file_load");

    rkau_event_id footstep = 0;
    rkau_event_id engine = 0;
    rkau_event_id alarm = 0;
    rkau_event_id music = 0;
    rkau_event_id line = 0;
    FIND(rkau_event_find, context, "footstep", &footstep);
    FIND(rkau_event_find, context, "engine", &engine);
    FIND(rkau_event_find, context, "alarm", &alarm);
    FIND(rkau_event_find, context, "music", &music);
    FIND(rkau_event_find, context, "line", &line);
    rkau_music_id fight = 0;
    rkau_music_section_id battle = 0;
    FIND(rkau_music_find, context, "fight", &fight);
    check(rkau_music_find_section(context, fight, "battle", 6, &battle), "battle");
    rkau_param_id surface = 0;
    rkau_param_id speed = 0;
    rkau_param_id rpm = 0;
    rkau_param_id danger = 0;
    uint32_t grass = 0;
    FIND(rkau_param_find, context, "surface", &surface);
    FIND(rkau_param_find, context, "speed", &speed);
    FIND(rkau_param_find, context, "rpm", &rpm);
    FIND(rkau_param_find, context, "danger", &danger);
    check(rkau_param_find_value(context, surface, "grass", 5, &grass), "grass");
    rkau_bus_id master = 0;
    rkau_bus_id game = 0;
    rkau_snapshot_id pause = 0;
    FIND(rkau_bus_find, context, "master", &master);
    FIND(rkau_bus_find, context, "game", &game);
    FIND(rkau_snapshot_find, context, "pause", &pause);
    /* doc-part-end */

    /* doc-part: debug-enable */
    rkau_debug_desc debug;
    memset(&debug, 0, sizeof(debug));
    debug.struct_size = sizeof(debug);
    debug.flags = RKAU_DEBUG_ALL;
    check(rkau_desktop_clock_get(&debug.clock), "rkau_desktop_clock_get");
    check(rkau_debug_enable(context, &debug), "rkau_debug_enable");
    /* doc-part-end */

    /* doc-part: play */
    /* The listener at the place of the camera, with no movement. */
    rkau_listener listener;
    memset(&listener, 0, sizeof(listener));
    listener.struct_size = sizeof(listener);
    listener.forward.z = -1.0f;
    listener.up.y = 1.0f;
    check(rkau_listener_set(context, &listener), "rkau_listener_set");

    /* Music and a line of dialog, which ducks the music. */
    rkau_instance music_sound = 0;
    check(rkau_event_play(context, music, &music_sound), "music");
    check(rkau_event_play(context, line, NULL), "line");

    /* An alarm 10 m in front of the listener, which points at it. */
    rkau_instance alarm_sound = 0;
    rkau_instance_position place;
    memset(&place, 0, sizeof(place));
    place.struct_size = sizeof(place);
    place.position.z = -10.0f;
    place.forward.z = 1.0f;
    check(rkau_event_play(context, alarm, &alarm_sound), "alarm");
    check(rkau_instance_set_position(context, alarm_sound, &place), "alarm place");

    /* Footsteps on grass: the start value of the parameter for the next
     * plays of the event. */
    check(rkau_event_set_param(context, footstep, surface, (float)grass), "surface");

    /* A car that drives past. */
    rkau_instance car = 0;
    check(rkau_event_play(context, engine, &car), "engine");
    /* doc-part-end */

    /* doc-part: loop */
    rkau_desktop_wav_writer* writer = NULL;
    check(rkau_desktop_wav_writer_create(output, strlen(output), 48000, 2, &writer),
          "rkau_desktop_wav_writer_create");
    float frames[2 * 800];
    for (int frame = 0; frame < 180 && writer != NULL; ++frame) {
        const float seconds = (float)frame / 60.0f;

        /* Hot reload: tell the context which files changed on the disk. */
        const char* path = NULL;
        size_t length = 0;
        while (rkau_desktop_watch_poll(watch, &path, &length) == RKAU_OK && path != NULL) {
            check(rkau_file_changed(context, path, length), "rkau_file_changed");
        }

        /* The game logic of this frame. */
        place.position.x = -20.0f + (13.0f * seconds);
        place.position.z = -5.0f;
        place.velocity.x = 13.0f;
        place.forward.z = 0.0f;
        check(rkau_instance_set_position(context, car, &place), "car place");
        check(rkau_instance_set_param(context, car, rpm, 1000.0f + (1500.0f * seconds)), "rpm");
        if (frame % 24 == 0) {
            rkau_instance step = 0;
            check(rkau_event_play(context, footstep, &step), "footstep");
            check(rkau_instance_set_param(context, step, speed, 4.0f), "speed");
        }
        if (frame == 60) {
            /* The pause menu opens: the game sounds wait, and the music
             * gets quiet and dull. */
            check(rkau_snapshot_set_active(context, pause, 1), "pause on");
            check(rkau_bus_set_paused(context, game, 1), "pause game");
        } else if (frame == 90) {
            check(rkau_snapshot_set_active(context, pause, 0), "pause off");
            check(rkau_bus_set_paused(context, game, 0), "resume game");
        } else if (frame == 110) {
            /* Only the alarm waits. */
            check(rkau_instance_set_paused(context, alarm_sound, 1), "pause alarm");
        } else if (frame == 140) {
            check(rkau_instance_set_paused(context, alarm_sound, 0), "resume alarm");
        } else if (frame == 165) {
            check(rkau_instance_stop(context, car, RKAU_FADE_EVENT), "stop car");
            check(rkau_instance_stop(context, alarm_sound, 0.1f), "stop alarm");
        }

        check(rkau_context_update(context, 1.0f / 60.0f), "rkau_context_update");

        /* The audio thread. Here the same thread renders the sound of the
         * frame into the file. */
        check(rkau_context_render(context, frames, 800), "rkau_context_render");
        check(rkau_desktop_wav_writer_write(writer, frames, 800), "rkau_desktop_wav_writer_write");
    }
    check(rkau_desktop_wav_writer_close(writer), "rkau_desktop_wav_writer_close");
    /* doc-part-end */

    /* doc-part: state */
    rkau_instance_state state = RKAU_INSTANCE_STATE_ENDED;
    check(rkau_instance_get_state(context, car, &state), "rkau_instance_get_state");
    printf("the car is %s\n", state == RKAU_INSTANCE_STATE_STOPPING ? "stopping" : "not stopping");
    printf("%d instances ended\n", ended);
    /* doc-part-end */

    /* doc-part: position */
    /* A fight stops the music, which goes on from the same place after it. */
    double music_position = 0.0;
    check(rkau_instance_get_play_position(context, music_sound, &music_position), "position");
    check(rkau_instance_stop(context, music_sound, 1.0f), "stop music");
    /* doc-part-end */

    /* doc-part: music */
    /* The fight has its own music, which starts with its section "calm". */
    check(rkau_music_play(context, fight, 0), "fight music");
    check(rkau_context_update(context, 1.0f / 60.0f), "rkau_context_update");
    /* The first enemy attacks. The music changes at the next bar line: */
    check(rkau_music_play(context, fight, battle), "battle music");
    check(rkau_context_update(context, 1.0f / 60.0f), "rkau_context_update");
    /* The fight gets harder, and the drums come in: */
    check(rkau_music_set_param(context, fight, danger, 0.8f), "danger");
    check(rkau_context_update(context, 1.0f / 60.0f), "rkau_context_update");
    /* The fight is over: */
    check(rkau_music_stop(context, 2.0f), "stop fight music");
    /* doc-part-end */
    double presses[] = {0.05, 0.03, 0.04};
    check(rkau_context_set_output_delay(context, corrected_delay(0.01f, presses, 3)),
          "rkau_context_set_output_delay");
    if (is_on_beat(context, desc.clock.now(desc.clock.user_data))) {
        printf("on the beat\n");
    }

    /* doc-part: position-back */
    /* After the fight: */
    check(rkau_event_play_at(context, music, music_position, &music_sound), "music again");
    /* doc-part-end */

    /* doc-part: end-loop */
    /* The level is done: the music plays its last bars, and ends. */
    check(rkau_instance_end_loop(context, music_sound), "end loop");
    /* doc-part-end */

    print_debug(context, master);

    /* The settings of the player: a little quieter, and mono. */
    set_player_volume(context, master, 0.9f);
    set_mono_output(context, true);

    /* doc-part: level-end */
    /* The level ends: all sounds of the game world fade out in 0.5 s. */
    check(rkau_bus_stop_all(context, game, 0.5f), "stop game");
    check(rkau_context_update(context, 1.0f / 60.0f), "rkau_context_update");
    /* doc-part-end */

    /* doc-part: destroy */
    check(rkau_context_destroy(context), "rkau_context_destroy");
    rkau_desktop_watch_destroy(watch);
    rkau_desktop_files_destroy(files);
    /* doc-part-end */
    return problems == 0 ? 0 : 1;
}
