/*
 * The tiny sample: a window that plays sound events on key presses, through
 * the SDL3 backend adapter, on the default audio device.
 *
 *   1    plays the hum, or stops it with a fade when it plays
 *   2    plays the beep
 *   3    plays the chord (an event with two sound paths)
 *   D    prints the debug data: render times, bus levels, voices, pools,
 *        memory and counters
 *   Esc  quits
 *
 * With --auto, the sample presses the keys itself on a timer and quits after
 * about 5 seconds. It then fails on an error in a file, a file that it cannot
 * read, a warning about a sound file (missing or broken) or a failed call, so
 * that a test can run it (with the dummy audio and video drivers of SDL3).
 *
 * The sample reads tiny.toml and the sounds/ folder next to its program file,
 * through the desktop file interface. It watches these files: save a change of
 * one while the sample runs, for example a new volume_db of the hum, to hear
 * it at once. A broken file prints its errors, and the old data plays on.
 */
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_audio_desktop.h"
#include "rakit_audio_sdl3.h"

#include <SDL3/SDL.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The time of the fade when key 1 stops the hum. */
#define HUM_FADE_SECONDS 0.5f
/* How long a box of the window stays lit after its key. */
#define FLASH_NS (300ull * SDL_NS_PER_MS)

/* ---- Host side: allocator and diagnostics ---- */

/* A heap allocator that keeps the start of each heap block in front of the
 * aligned block. */
static void* host_allocate(void* user_data, size_t size, size_t alignment, rkau_memory_tag tag) {
    (void)user_data;
    (void)tag;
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
    (void)user_data;
    (void)size;
    (void)alignment;
    (void)tag;
    void* base = NULL;
    memcpy(&base, (unsigned char*)memory - sizeof(void*), sizeof(void*));
    free(base);
}

/* True when `text` (`length` bytes) contains the zero-ended `part`. */
static int contains(const char* text, size_t length, const char* part) {
    const size_t part_length = strlen(part);
    for (size_t i = 0; i + part_length <= length; ++i) {
        if (memcmp(text + i, part, part_length) == 0) {
            return 1;
        }
    }
    return 0;
}

/* Prints each warning and error in a file. Counts the errors, and the
 * warnings about a sound file: the library plays a missing or broken sound
 * file as silence, with a warning. */
static void report(void* user_data, const rkau_diagnostic* diagnostic) {
    if (diagnostic->severity == RKAU_SEVERITY_ERROR ||
        contains(diagnostic->message, diagnostic->message_length, "sound file")) {
        ++*(int*)user_data;
    }
    fprintf(stderr, "%s: %.*s:%u:%u: %.*s\n",
            diagnostic->severity == RKAU_SEVERITY_ERROR ? "error" : "warning",
            (int)diagnostic->file_length, diagnostic->file, (unsigned)diagnostic->line,
            (unsigned)diagnostic->column, (int)diagnostic->message_length, diagnostic->message);
}

/* The file interface of the watch, with a count of the loads that failed: a
 * missing sound file is only a warning for the library. */
typedef struct CountedFiles {
    rkau_file_interface files;
    int failed_loads;
} CountedFiles;

static rkau_result counted_load(void* user_data, const char* path, size_t path_length,
                                const void** out_data, size_t* out_size) {
    CountedFiles* counted = (CountedFiles*)user_data;
    const rkau_result result =
        counted->files.load(counted->files.user_data, path, path_length, out_data, out_size);
    if (result != RKAU_OK) {
        ++counted->failed_loads;
    }
    return result;
}

static void counted_release(void* user_data, const void* data, size_t size) {
    const CountedFiles* counted = (const CountedFiles*)user_data;
    counted->files.release(counted->files.user_data, data, size);
}

/* ---- The sample ---- */

enum { KEY_HUM, KEY_BEEP, KEY_CHORD, KEY_COUNT };

typedef struct Sample {
    rkau_context* context;
    rkau_event_id events[KEY_COUNT];
    /* The handle of the hum while it can play, else 0. */
    rkau_instance hum;
    /* The time of the last press of each key, or 0. */
    uint64_t pressed_at[KEY_COUNT];
    /* Failed calls of the C API. */
    int failures;
} Sample;

static const char* const event_names[KEY_COUNT] = {"hum", "beep", "chord"};

static void check(Sample* sample, rkau_result result, const char* what) {
    if (result != RKAU_OK) {
        fprintf(stderr, "%s failed: result %d\n", what, (int)result);
        ++sample->failures;
    }
}

static void press(Sample* sample, int key) {
    sample->pressed_at[key] = SDL_GetTicksNS();
    if (key == KEY_HUM && sample->hum != 0) {
        /* A stale handle means the hum ended by itself: play it again. */
        const rkau_result result =
            rkau_instance_stop(sample->context, sample->hum, HUM_FADE_SECONDS);
        sample->hum = 0;
        if (result != RKAU_ERROR_STALE_HANDLE) {
            check(sample, result, "rkau_instance_stop");
            printf("stop hum\n");
            return;
        }
    }
    printf("play %s\n", event_names[key]);
    rkau_instance* handle = key == KEY_HUM ? &sample->hum : NULL;
    check(sample, rkau_event_play(sample->context, sample->events[key], handle), "rkau_event_play");
}

/* ---- The debug dump of key D ---- */

/* A linear level in dB, -120 for silence. */
static double level_db(float level) {
    return level > 0.000001f ? 20.0 * log10((double)level) : -120.0;
}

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

/* Prints the levels of each channel of the bus `name`. */
static void print_bus(rkau_context* context, const char* name) {
    rkau_bus_id bus = 0;
    rkau_debug_bus_levels levels;
    memset(&levels, 0, sizeof(levels));
    levels.struct_size = sizeof(levels);
    if (rkau_bus_find(context, name, strlen(name), &bus) != RKAU_OK ||
        rkau_debug_get_bus_levels(context, bus, &levels) != RKAU_OK) {
        return;
    }
    printf("  %-8s", name);
    for (uint32_t channel = 0; channel < levels.channel_count; ++channel) {
        printf("  ch%u peak %6.1f dB rms %6.1f dB", (unsigned)channel,
               level_db(levels.peak[channel]), level_db(levels.rms[channel]));
    }
    printf("\n");
}

/* Prints all debug data of the context: the tools of rakit_audio_debug.h. */
static void print_debug_data(rkau_context* context) {
    rkau_debug_render_times times;
    memset(&times, 0, sizeof(times));
    times.struct_size = sizeof(times);
    rkau_debug_get_render_times(context, &times);
    printf("render: last %.0f us (%u frames); window of %u calls: average %.0f us, max %.0f us, "
           "load %.2f%% average, %.2f%% max\n",
           (double)times.last_microseconds, (unsigned)times.last_frames,
           (unsigned)times.window_calls, (double)times.average_microseconds,
           (double)times.max_microseconds, 100.0 * (double)times.average_load,
           100.0 * (double)times.max_load);

    printf("bus levels:\n");
    print_bus(context, "master");

    rkau_debug_voice voices[16];
    memset(voices, 0, sizeof(voices));
    voices[0].struct_size = sizeof(voices[0]);
    uint32_t count = 0;
    rkau_debug_get_voices(context, voices, 16u, &count);
    printf("voices: %u live instances\n", (unsigned)count);
    for (uint32_t index = 0; index < count && index < 16u; ++index) {
        const rkau_debug_voice* voice = &voices[index];
        printf("  %-8.*s bus %-8.*s %-8s priority %3u %7.1f dB %6.2f s\n",
               (int)voice->event_name_length, voice->event_name, (int)voice->bus_name_length,
               voice->bus_name, state_name(voice->state), (unsigned)voice->priority,
               (double)voice->loudness_db, voice->play_seconds);
    }

    static const char* const pool_names[] = {"instances", "voices",  "commands",
                                             "decoders",  "streams", "markers"};
    printf("pools:\n");
    for (rkau_debug_pool pool = RKAU_DEBUG_POOL_INSTANCES; pool <= RKAU_DEBUG_POOL_MARKERS;
         ++pool) {
        rkau_debug_pool_use use;
        memset(&use, 0, sizeof(use));
        use.struct_size = sizeof(use);
        rkau_debug_get_pool(context, pool, &use);
        printf("  %-10s %4u of %4u used, peak %4u, %8llu bytes\n", pool_names[pool],
               (unsigned)use.used, (unsigned)use.size, (unsigned)use.peak_used,
               (unsigned long long)use.bytes);
    }

    static const char* const tag_names[] = {"context",   "pool",   "event", "sound",
                                            "temporary", "stream", "mix",   "plugin"};
    printf("memory:\n");
    for (rkau_memory_tag tag = RKAU_MEMORY_TAG_CONTEXT; tag <= RKAU_MEMORY_TAG_PLUGIN; ++tag) {
        rkau_debug_memory memory;
        memset(&memory, 0, sizeof(memory));
        memory.struct_size = sizeof(memory);
        rkau_debug_get_memory(context, tag, &memory);
        printf("  %-10s %10llu bytes, peak %10llu\n", tag_names[tag],
               (unsigned long long)memory.current_bytes, (unsigned long long)memory.peak_bytes);
    }

    rkau_debug_counters counters;
    memset(&counters, 0, sizeof(counters));
    counters.struct_size = sizeof(counters);
    rkau_debug_get_counters(context, &counters);
    printf("counters: %llu stream underruns, %llu dropped markers\n",
           (unsigned long long)counters.stream_underruns,
           (unsigned long long)counters.dropped_markers);
}

static void draw(SDL_Renderer* renderer, const Sample* sample) {
    const uint64_t now = SDL_GetTicksNS();
    SDL_SetRenderDrawColor(renderer, 24, 26, 33, 255);
    SDL_RenderClear(renderer);
    for (int key = 0; key < KEY_COUNT; ++key) {
        const int lit = sample->pressed_at[key] != 0 && now - sample->pressed_at[key] < FLASH_NS;
        SDL_FRect box;
        box.x = 20.0f + (float)key * 150.0f;
        box.y = 60.0f;
        box.w = 130.0f;
        box.h = 80.0f;
        if (lit) {
            SDL_SetRenderDrawColor(renderer, 240, 180, 60, 255);
        } else {
            SDL_SetRenderDrawColor(renderer, 60, 66, 82, 255);
        }
        SDL_RenderFillRect(renderer, &box);
        char label[32];
        snprintf(label, sizeof(label), "%d %s", key + 1, event_names[key]);
        SDL_SetRenderDrawColor(renderer, 255, 255, 255, 255);
        SDL_RenderDebugText(renderer, box.x + 12.0f, box.y + 36.0f, label);
    }
    SDL_RenderDebugText(renderer, 20.0f, 20.0f,
                        "Rakit Audio: press 1, 2 or 3. D prints debug data. Esc quits.");
    SDL_RenderDebugText(renderer, 20.0f, 160.0f, "1 plays the hum, or stops it when it plays.");
    SDL_RenderPresent(renderer);
}

/* A press of the --auto script. KEY_DEBUG is the D key. */
enum { KEY_DEBUG = KEY_COUNT };

typedef struct Step {
    uint64_t at_ms;
    int key;
} Step;

static const Step auto_steps[] = {
    {300, KEY_BEEP},  {900, KEY_HUM},  {1700, KEY_CHORD}, {2000, KEY_DEBUG},
    {2500, KEY_BEEP}, {3300, KEY_HUM}, {4300, KEY_CHORD},
};
#define AUTO_END_MS 5300u

static int key_of(SDL_Keycode code) {
    switch (code) {
    case SDLK_1:
    case SDLK_KP_1:
        return KEY_HUM;
    case SDLK_2:
    case SDLK_KP_2:
        return KEY_BEEP;
    case SDLK_3:
    case SDLK_KP_3:
        return KEY_CHORD;
    case SDLK_D:
        return KEY_DEBUG;
    default:
        return -1;
    }
}

/* Loads the files again that changed on the disk. The report callback prints
 * the errors in them. */
static void reload_changed_files(rkau_desktop_watch* watch, Sample* sample) {
    const char* path = NULL;
    size_t length = 0;
    while (rkau_desktop_watch_poll(watch, &path, &length) == RKAU_OK && path != NULL) {
        const rkau_result result = rkau_file_changed(sample->context, path, length);
        printf("%s %.*s\n", result == RKAU_OK ? "loaded again:" : "kept the old data of",
               (int)length, path);
    }
}

/* Runs the window until Esc, a close of the window, or the end of the
 * --auto script. Gives 1 when the --auto script ran to its end. */
static int run(SDL_Renderer* renderer, Sample* sample, rkau_desktop_watch* watch, int automatic) {
    const uint64_t start = SDL_GetTicksNS();
    uint64_t last = start;
    size_t next_step = 0;
    int running = 1;
    int finished = 0;
    while (running) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_EVENT_QUIT) {
                running = 0;
            } else if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
                if (event.key.key == SDLK_ESCAPE) {
                    running = 0;
                } else if (key_of(event.key.key) == KEY_DEBUG) {
                    print_debug_data(sample->context);
                } else if (key_of(event.key.key) >= 0) {
                    press(sample, key_of(event.key.key));
                }
            }
        }
        const uint64_t now = SDL_GetTicksNS();
        if (automatic) {
            const uint64_t elapsed_ms = (now - start) / SDL_NS_PER_MS;
            while (next_step < sizeof(auto_steps) / sizeof(auto_steps[0]) &&
                   elapsed_ms >= auto_steps[next_step].at_ms) {
                if (auto_steps[next_step].key == KEY_DEBUG) {
                    print_debug_data(sample->context);
                } else {
                    press(sample, auto_steps[next_step].key);
                }
                ++next_step;
            }
            if (elapsed_ms >= AUTO_END_MS) {
                finished = 1;
                running = 0;
            }
        }
        reload_changed_files(watch, sample);
        /* The plays, stops and changes reach the audio thread at the update. */
        check(sample,
              rkau_context_update(sample->context, (float)(now - last) / (float)SDL_NS_PER_SECOND),
              "rkau_context_update");
        last = now;
        draw(renderer, sample);
        SDL_Delay(10);
    }
    return finished;
}

int main(int argc, char** argv) {
    int automatic = 0;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--auto") == 0) {
            automatic = 1;
        } else {
            const int help = strcmp(argv[i], "--help") == 0;
            fprintf(help ? stdout : stderr,
                    "usage: %s [--auto]\n"
                    "  keys: 1 plays or stops the hum, 2 plays the beep, 3 plays the chord,\n"
                    "  D prints the debug data, Esc quits. --auto presses the keys on a\n"
                    "  timer and quits.\n",
                    argv[0]);
            return help ? 0 : 2;
        }
    }

    if (!SDL_Init(SDL_INIT_AUDIO | SDL_INIT_VIDEO)) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Window* window = NULL;
    SDL_Renderer* renderer = NULL;
    if (!SDL_CreateWindowAndRenderer("Rakit Audio: tiny sample", 470, 200, 0, &window, &renderer)) {
        fprintf(stderr, "SDL_CreateWindowAndRenderer failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    /* The context gets the format of the default device, so that SDL3 needs
     * no change of format. */
    uint32_t sample_rate = 0;
    uint32_t channel_count = 0;
    if (rkau_sdl3_get_default_format(&sample_rate, &channel_count) != RKAU_OK) {
        fprintf(stderr, "no default audio device: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    printf("output: %u Hz, %u channels, audio driver %s\n", (unsigned)sample_rate,
           (unsigned)channel_count, SDL_GetCurrentAudioDriver());

    /* The files are next to the program file. */
    const char* base = SDL_GetBasePath();
    rkau_desktop_files* files = NULL;
    rkau_desktop_watch* watch = NULL;
    CountedFiles counted;
    memset(&counted, 0, sizeof(counted));
    if (rkau_desktop_files_create(base, base == NULL ? 0 : strlen(base), &files) != RKAU_OK ||
        rkau_desktop_watch_create(files, &watch) != RKAU_OK ||
        rkau_desktop_watch_get_interface(watch, &counted.files) != RKAU_OK) {
        fprintf(stderr, "cannot make the desktop file interface\n");
        rkau_desktop_watch_destroy(watch);
        rkau_desktop_files_destroy(files);
        SDL_Quit();
        return 1;
    }

    int file_problems = 0;
    rkau_context_desc desc;
    memset(&desc, 0, sizeof(desc));
    desc.struct_size = sizeof(desc);
    desc.version = RKAU_VERSION;
    desc.sample_rate = sample_rate;
    desc.channel_count = channel_count;
    desc.allocator.allocate = host_allocate;
    desc.allocator.deallocate = host_deallocate;
    desc.files.user_data = &counted;
    desc.files.load = counted_load;
    desc.files.release = counted_release;
    desc.diagnostics.user_data = &file_problems;
    desc.diagnostics.report = report;

    Sample sample;
    memset(&sample, 0, sizeof(sample));
    int status = 1;
    rkau_sdl3_device* device = NULL;
    if (rkau_context_create(&desc, &sample.context) != RKAU_OK) {
        fprintf(stderr, "rkau_context_create failed\n");
        goto done;
    }
    if (rkau_event_file_load(sample.context, "tiny.toml", strlen("tiny.toml")) != RKAU_OK) {
        fprintf(stderr, "cannot load tiny.toml next to the program\n");
        goto done;
    }
    for (int key = 0; key < KEY_COUNT; ++key) {
        if (rkau_event_find(sample.context, event_names[key], strlen(event_names[key]),
                            &sample.events[key]) != RKAU_OK) {
            fprintf(stderr, "tiny.toml has no event %s\n", event_names[key]);
            goto done;
        }
    }
    /* All debug data, for key D. */
    rkau_debug_desc debug;
    memset(&debug, 0, sizeof(debug));
    debug.struct_size = sizeof(debug);
    debug.flags = RKAU_DEBUG_ALL;
    if (rkau_desktop_clock_get(&debug.clock) != RKAU_OK ||
        rkau_debug_enable(sample.context, &debug) != RKAU_OK) {
        fprintf(stderr, "cannot turn on the debug data\n");
        goto done;
    }
    const rkau_result opened =
        rkau_sdl3_device_open(sample.context, sample_rate, channel_count, &device);
    if (opened != RKAU_OK) {
        fprintf(stderr, "cannot open the audio device (result %d): %s\n", (int)opened,
                SDL_GetError());
        goto done;
    }

    const int finished = run(renderer, &sample, watch, automatic);
    status = 0;
    if (sample.failures != 0) {
        fprintf(stderr, "%d calls failed\n", sample.failures);
        status = 1;
    }
    if (automatic && (!finished || file_problems != 0 || counted.failed_loads != 0)) {
        fprintf(stderr,
                "--auto failed: script %s, %d errors or sound file warnings, %d files not read\n",
                finished ? "finished" : "stopped early", file_problems, counted.failed_loads);
        status = 1;
    }

done:
    /* The device stops its renders before the context goes. */
    rkau_sdl3_device_close(device);
    rkau_context_destroy(sample.context);
    rkau_desktop_watch_destroy(watch);
    rkau_desktop_files_destroy(files);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return status;
}
