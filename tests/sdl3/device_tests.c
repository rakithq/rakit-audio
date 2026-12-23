/*
 * Tests of the SDL3 backend adapter, with the dummy audio driver of SDL3: it
 * calls the stream callback at the speed of a real device but plays nothing,
 * so the tests need no audio device. A C program, as the adapter is a host
 * of the C API.
 */
#include "c_heap_allocator.h"
#include "rakit_audio.h"
#include "rakit_audio_sdl3.h"
#include "sdl3/format.h"

#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_timer.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition);          \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

/* ---- Host side: files from memory ---- */

static const char events_toml[] = "[events.tone]\nsounds = ['tone.wav']\n";

/* A 16-bit mono WAV file: 0.05 s of a 440 Hz sine at half scale, 48000 frames
 * per second. */
#define TONE_FRAMES 2400u
static unsigned char tone_wav[44 + (TONE_FRAMES * 2u)];

static void put_u16(unsigned char* bytes, uint32_t value) {
    bytes[0] = (unsigned char)(value & 0xFFu);
    bytes[1] = (unsigned char)((value >> 8u) & 0xFFu);
}

static void put_u32(unsigned char* bytes, uint32_t value) {
    put_u16(bytes, value & 0xFFFFu);
    put_u16(bytes + 2, value >> 16u);
}

static void make_tone_wav(void) {
    const uint32_t data_size = TONE_FRAMES * 2u;
    memcpy(tone_wav, "RIFF", 4);
    put_u32(tone_wav + 4, 36u + data_size);
    memcpy(tone_wav + 8, "WAVEfmt ", 8);
    put_u32(tone_wav + 16, 16u);
    put_u16(tone_wav + 20, 1u);
    put_u16(tone_wav + 22, 1u);
    put_u32(tone_wav + 24, 48000u);
    put_u32(tone_wav + 28, 96000u);
    put_u16(tone_wav + 32, 2u);
    put_u16(tone_wav + 34, 16u);
    memcpy(tone_wav + 36, "data", 4);
    put_u32(tone_wav + 40, data_size);
    for (uint32_t i = 0; i < TONE_FRAMES; ++i) {
        const double value = 0.5 * sin(2.0 * 3.141592653589793 * 440.0 * (double)i / 48000.0);
        const int32_t sample = (int32_t)lround(value * 32767.0);
        put_u16(tone_wav + 44 + (i * 2u), (uint32_t)sample & 0xFFFFu);
    }
}

static rkau_result load_file(void* user_data, const char* path, size_t path_length,
                             const void** out_data, size_t* out_size) {
    (void)user_data;
    *out_data = NULL;
    *out_size = 0;
    if (path_length == strlen("sfx/events.toml") &&
        memcmp(path, "sfx/events.toml", path_length) == 0) {
        *out_data = events_toml;
        *out_size = sizeof(events_toml) - 1u;
        return RKAU_OK;
    }
    if (path_length == strlen("sfx/tone.wav") && memcmp(path, "sfx/tone.wav", path_length) == 0) {
        *out_data = tone_wav;
        *out_size = sizeof(tone_wav);
        return RKAU_OK;
    }
    return RKAU_ERROR_FILE_READ;
}

static void release_file(void* user_data, const void* data, size_t size) {
    (void)user_data;
    (void)data;
    (void)size;
}

/* A context with the tone event loaded, or null. */
static rkau_context* make_context(uint32_t sample_rate, uint32_t channel_count) {
    rkau_context_desc desc;
    memset(&desc, 0, sizeof(desc));
    desc.struct_size = sizeof(desc);
    desc.version = RKAU_VERSION;
    desc.sample_rate = sample_rate;
    desc.channel_count = channel_count;
    desc.allocator.allocate = c_heap_allocate;
    desc.allocator.deallocate = c_heap_deallocate;
    desc.files.load = load_file;
    desc.files.release = release_file;
    rkau_context* context = NULL;
    if (rkau_context_create(&desc, &context) != RKAU_OK) {
        return NULL;
    }
    if (rkau_event_file_load(context, "sfx/events.toml", strlen("sfx/events.toml")) != RKAU_OK) {
        rkau_context_destroy(context);
        return NULL;
    }
    return context;
}

/* Plays the tone. Gives its handle, or 0. */
static rkau_instance play_tone(rkau_context* context) {
    rkau_event_id event = 0;
    rkau_instance instance = 0;
    if (rkau_event_find(context, "tone", 4, &event) != RKAU_OK ||
        rkau_event_play(context, event, &instance) != RKAU_OK) {
        return 0;
    }
    rkau_context_update(context, 0.0f);
    return instance;
}

/* True when the instance ends within `milliseconds`. An instance ends only
 * when rkau_context_render plays its sound to the end, so this shows that the
 * device renders the context. A stop with a long fade does not end the
 * 0.05 s tone sooner, and it tells when the handle is stale. */
static int ends_within(rkau_context* context, rkau_instance instance, uint32_t milliseconds) {
    for (uint32_t waited = 0; waited < milliseconds; waited += 10u) {
        SDL_Delay(10);
        rkau_context_update(context, 0.01f);
        if (rkau_instance_stop(context, instance, 10.0f) == RKAU_ERROR_STALE_HANDLE) {
            return 1;
        }
    }
    return 0;
}

/* ---- Tests ---- */

/* The context format for each device format: the rate is limited to the
 * range of a context, and the channels go down to the next layout that a
 * context has. */
static void test_context_format_for_a_device_format(void) {
    const struct {
        int rate;
        int channels;
        uint32_t expected_rate;
        uint32_t expected_channels;
    } cases[] = {
        {48000, 2, 48000, 2},   {44100, 1, 44100, 2},   {22050, 0, 22050, 2},
        {48000, 3, 48000, 2},   {48000, 5, 48000, 2},   {48000, 6, 48000, 6},
        {48000, 7, 48000, 6},   {48000, 8, 48000, 8},   {48000, 16, 48000, 8},
        {8000, 2, 8000, 2},     {7999, 2, 8000, 2},     {0, 2, 8000, 2},
        {-1, 2, 8000, 2},       {192000, 2, 192000, 2}, {192001, 2, 192000, 2},
        {384000, 8, 192000, 8},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        uint32_t rate = 1;
        uint32_t channels = 1;
        rakit_audio_sdl3_choose_context_format(cases[i].rate, cases[i].channels, &rate, &channels);
        if (rate != cases[i].expected_rate || channels != cases[i].expected_channels) {
            fprintf(stderr, "device %d Hz, %d channels: got %u Hz, %u channels\n", cases[i].rate,
                    cases[i].channels, (unsigned)rate, (unsigned)channels);
            ++failures;
        }
    }
}

static void test_functions_need_the_audio_subsystem(void) {
    uint32_t rate = 1;
    uint32_t channels = 1;
    CHECK(rkau_sdl3_get_default_format(&rate, &channels) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rate == 0 && channels == 0);
    rkau_context* context = make_context(48000, 2);
    CHECK(context != NULL);
    rkau_sdl3_device* device = (rkau_sdl3_device*)&rate;
    CHECK(rkau_sdl3_device_open(context, 48000, 2, &device) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(device == NULL);
    rkau_context_destroy(context);
}

static void test_default_format_is_a_context_format(void) {
    uint32_t rate = 0;
    uint32_t channels = 0;
    CHECK(rkau_sdl3_get_default_format(&rate, &channels) == RKAU_OK);
    /* The format is the choice for the format of the default device. */
    SDL_AudioSpec spec;
    SDL_zero(spec);
    CHECK(SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL));
    uint32_t expected_rate = 0;
    uint32_t expected_channels = 0;
    rakit_audio_sdl3_choose_context_format(spec.freq, spec.channels, &expected_rate,
                                           &expected_channels);
    CHECK(rate == expected_rate && channels == expected_channels);
    CHECK(rate >= RKAU_MIN_SAMPLE_RATE && rate <= RKAU_MAX_SAMPLE_RATE);
    CHECK(channels == 2 || channels == 6 || channels == 8);
    rate = 1;
    CHECK(rkau_sdl3_get_default_format(&rate, NULL) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rate == 0);
    channels = 1;
    CHECK(rkau_sdl3_get_default_format(NULL, &channels) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(channels == 0);
}

static void test_open_rejects_bad_arguments(void) {
    rkau_context* context = make_context(48000, 2);
    CHECK(context != NULL);
    CHECK(rkau_sdl3_device_open(context, 48000, 2, NULL) == RKAU_ERROR_INVALID_ARGUMENT);
    const uint32_t bad_formats[][2] = {
        {48000, 0}, {48000, 1}, {48000, 3}, {48000, 7}, {48000, 9}, {7999, 2}, {192001, 2}, {0, 2},
    };
    for (size_t i = 0; i < sizeof(bad_formats) / sizeof(bad_formats[0]); ++i) {
        rkau_sdl3_device* device = (rkau_sdl3_device*)&failures;
        CHECK(rkau_sdl3_device_open(context, bad_formats[i][0], bad_formats[i][1], &device) ==
              RKAU_ERROR_INVALID_ARGUMENT);
        CHECK(device == NULL);
    }
    rkau_sdl3_device* device = (rkau_sdl3_device*)&failures;
    CHECK(rkau_sdl3_device_open(NULL, 48000, 2, &device) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(device == NULL);
    rkau_context_destroy(context);
}

static void test_close_accepts_null(void) {
    CHECK(rkau_sdl3_device_close(NULL) == RKAU_OK);
}

/* The device renders the context in each format. The buffer of the device
 * must be large enough for 8 channels, and the context is destroyed right
 * after the close: the address sanitizer finds a render after that. */
static void test_device_renders_the_context(uint32_t sample_rate, uint32_t channel_count) {
    rkau_context* context = make_context(sample_rate, channel_count);
    CHECK(context != NULL);
    if (context == NULL) {
        return;
    }
    rkau_sdl3_device* device = NULL;
    CHECK(rkau_sdl3_device_open(context, sample_rate, channel_count, &device) == RKAU_OK);
    CHECK(device != NULL);
    const rkau_instance instance = play_tone(context);
    CHECK(instance != 0);
    if (!ends_within(context, instance, 3000)) {
        fprintf(stderr, "the tone did not end at %u Hz with %u channels\n", (unsigned)sample_rate,
                (unsigned)channel_count);
        ++failures;
    }
    CHECK(rkau_sdl3_device_close(device) == RKAU_OK);
    rkau_context_destroy(context);
}

/* With no device, nothing renders, so the tone never ends: this shows that
 * ends_within() needs the device. */
static void test_without_a_device_the_tone_does_not_end(void) {
    rkau_context* context = make_context(48000, 2);
    CHECK(context != NULL);
    if (context == NULL) {
        return;
    }
    const rkau_instance instance = play_tone(context);
    CHECK(!ends_within(context, instance, 200));
    rkau_context_destroy(context);
}

/* Two contexts, each with its own device, play at the same time. */
static void test_two_devices_render_two_contexts(void) {
    rkau_context* first = make_context(48000, 2);
    rkau_context* second = make_context(44100, 6);
    CHECK(first != NULL && second != NULL);
    if (first == NULL || second == NULL) {
        rkau_context_destroy(first);
        rkau_context_destroy(second);
        return;
    }
    rkau_sdl3_device* first_device = NULL;
    rkau_sdl3_device* second_device = NULL;
    CHECK(rkau_sdl3_device_open(first, 48000, 2, &first_device) == RKAU_OK);
    CHECK(rkau_sdl3_device_open(second, 44100, 6, &second_device) == RKAU_OK);
    const rkau_instance first_tone = play_tone(first);
    const rkau_instance second_tone = play_tone(second);
    CHECK(ends_within(first, first_tone, 3000));
    CHECK(ends_within(second, second_tone, 3000));
    CHECK(rkau_sdl3_device_close(first_device) == RKAU_OK);
    CHECK(rkau_sdl3_device_close(second_device) == RKAU_OK);
    rkau_context_destroy(first);
    rkau_context_destroy(second);
}

/* The clock is the one of the input events of SDL3. */
static void test_clock_is_the_clock_of_sdl3(void) {
    rkau_clock clock;
    memset(&clock, 0, sizeof(clock));
    CHECK(rkau_sdl3_get_clock(NULL) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_sdl3_get_clock(&clock) == RKAU_OK);
    CHECK(clock.now != NULL);
    if (clock.now == NULL) {
        return;
    }
    const uint64_t before = SDL_GetTicksNS();
    const uint64_t now = clock.now(clock.user_data);
    CHECK(before <= now && now <= SDL_GetTicksNS());
}

/* The delay is one buffer of the device. */
static void test_delay_is_one_buffer(void) {
    rkau_context* context = make_context(48000, 2);
    CHECK(context != NULL);
    rkau_sdl3_device* device = NULL;
    CHECK(rkau_sdl3_device_open(context, 48000, 2, &device) == RKAU_OK);
    SDL_AudioSpec spec;
    SDL_zero(spec);
    int frames = 0;
    CHECK(SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, &frames));
    float delay = -1.0f;
    CHECK(rkau_sdl3_device_get_delay(device, &delay) == RKAU_OK);
    CHECK(frames > 0 && spec.freq > 0);
    CHECK(fabsf(delay - ((float)frames / (float)spec.freq)) < 1e-6f);
    CHECK(rkau_context_set_output_delay(context, delay) == RKAU_OK);
    CHECK(rkau_sdl3_device_get_delay(device, NULL) == RKAU_ERROR_INVALID_ARGUMENT);
    delay = -1.0f;
    CHECK(rkau_sdl3_device_get_delay(NULL, &delay) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(delay == 0.0f);
    CHECK(rkau_sdl3_device_close(device) == RKAU_OK);
    rkau_context_destroy(context);
}

/* SDL_Quit destroys the stream of an open device. A close after it only
 * frees the device: the address sanitizer finds a second destroy. */
static void test_close_after_sdl_quit_frees_the_device(void) {
    rkau_context* context = make_context(48000, 2);
    CHECK(context != NULL);
    rkau_sdl3_device* device = NULL;
    CHECK(rkau_sdl3_device_open(context, 48000, 2, &device) == RKAU_OK);
    SDL_Quit();
    float delay = -1.0f;
    CHECK(rkau_sdl3_device_get_delay(device, &delay) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(delay == 0.0f);
    CHECK(rkau_sdl3_device_close(device) == RKAU_OK);
    rkau_context_destroy(context);
}

int main(void) {
    make_tone_wav();
    test_context_format_for_a_device_format();
    test_functions_need_the_audio_subsystem();

    SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "dummy", SDL_HINT_OVERRIDE);
    if (!SDL_Init(SDL_INIT_AUDIO)) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    test_default_format_is_a_context_format();
    test_open_rejects_bad_arguments();
    test_close_accepts_null();
    test_without_a_device_the_tone_does_not_end();
    test_device_renders_the_context(48000, 2);
    test_device_renders_the_context(44100, 6);
    test_device_renders_the_context(96000, 8);
    test_device_renders_the_context(RKAU_MIN_SAMPLE_RATE, 2);
    test_device_renders_the_context(RKAU_MAX_SAMPLE_RATE, 8);
    test_two_devices_render_two_contexts();
    test_clock_is_the_clock_of_sdl3();
    test_delay_is_one_buffer();
    test_close_after_sdl_quit_frees_the_device();

    if (failures != 0) {
        fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    printf("all SDL3 adapter tests passed\n");
    return 0;
}
