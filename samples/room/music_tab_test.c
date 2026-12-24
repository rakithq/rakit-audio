/* Tests the Music tab of the sound test room with the real events.toml, but no
 * audio device and no window. The test is the audio device: it renders 10 ms at
 * a time, and moves the clock of the context by the same time. The first
 * argument is the folder of the room. */

#include "c_heap_allocator.h"
#include "rakit_audio_debug.h"
#include "rakit_audio_desktop.h"
#include "room.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RATE 48000u
#define BLOCK 480u
#define MS UINT64_C(1000000)

static int failures;

static void expect(int passed, const char* what, int line) {
    if (!passed) {
        printf("music_tab_test.c:%d: failed: %s\n", line, what);
        ++failures;
    }
}

#define EXPECT(condition) expect((condition), #condition, __LINE__)

/* ---- The host of the audio context ---- */

typedef struct test_host {
    const char* folder;
    rkau_desktop_files* files;
    rkau_file_interface disk;
    /* The text of events.toml, or NULL for the one of the folder. */
    const char* events;
    rkau_context* audio;
    uint64_t now;
    double loudest;
    music_tab tab;
} test_host;

static uint64_t read_clock(void* user_data) {
    return *(const uint64_t*)user_data;
}

static rkau_result load_file(void* user_data, const char* path, size_t path_length,
                             const void** out_data, size_t* out_size) {
    const test_host* host = user_data;
    if (host->events != NULL && path_length == 11 && memcmp(path, "events.toml", 11) == 0) {
        *out_data = host->events;
        *out_size = strlen(host->events);
        return RKAU_OK;
    }
    return host->disk.load(host->disk.user_data, path, path_length, out_data, out_size);
}

static void release_file(void* user_data, const void* data, size_t size) {
    const test_host* host = user_data;
    if (data != host->events) {
        host->disk.release(host->disk.user_data, data, size);
    }
}

static rkau_result open_stream(void* user_data, const char* path, size_t path_length,
                               void** out_stream, uint64_t* out_size) {
    char full[512];
    FILE* file;
    long size;
    snprintf(full, sizeof(full), "%s/%.*s", ((const test_host*)user_data)->folder, (int)path_length,
             path);
    file = fopen(full, "rb");
    if (file == NULL) {
        return RKAU_ERROR_NOT_FOUND;
    }
    fseek(file, 0, SEEK_END);
    size = ftell(file);
    *out_stream = file;
    *out_size = (uint64_t)size;
    return RKAU_OK;
}

static rkau_result read_stream(void* user_data, void* stream, uint64_t offset, void* buffer,
                               size_t size, rkau_stream_request* request) {
    size_t read = 0;
    (void)user_data;
    if (fseek(stream, (long)offset, SEEK_SET) == 0) {
        read = fread(buffer, 1, size, stream);
    }
    rkau_stream_read_complete(request, read == size ? RKAU_OK : RKAU_ERROR_FILE_READ, read);
    return RKAU_OK;
}

static void close_stream(void* user_data, void* stream) {
    (void)user_data;
    fclose(stream);
}

static void report(void* user_data, const rkau_diagnostic* diagnostic) {
    (void)user_data;
    printf("%.*s:%u: %.*s\n", (int)diagnostic->file_length, diagnostic->file,
           (unsigned)diagnostic->line, (int)diagnostic->message_length, diagnostic->message);
    ++failures;
}

static void start(test_host* host, const char* folder) {
    rkau_context_desc desc;
    memset(host, 0, sizeof(*host));
    host->folder = folder;
    host->now = 1000 * MS;
    memset(&desc, 0, sizeof(desc));
    desc.struct_size = sizeof(desc);
    desc.version = RKAU_VERSION;
    desc.sample_rate = RATE;
    desc.channel_count = 2;
    desc.allocator.allocate = c_heap_allocate;
    desc.allocator.deallocate = c_heap_deallocate;
    desc.diagnostics.report = report;
    desc.streams.user_data = host;
    desc.streams.open = open_stream;
    desc.streams.read = read_stream;
    desc.streams.close = close_stream;
    desc.clock.now = read_clock;
    desc.clock.user_data = &host->now;
    desc.files.user_data = host;
    desc.files.load = load_file;
    desc.files.release = release_file;
    if (rkau_desktop_files_create(folder, strlen(folder), &host->files) != RKAU_OK ||
        rkau_desktop_files_get_interface(host->files, &host->disk) != RKAU_OK ||
        rkau_context_create(&desc, &host->audio) != RKAU_OK ||
        rkau_event_file_load(host->audio, "events.toml", 11) != RKAU_OK ||
        rkau_mix_load(host->audio, "mix.toml", 8) != RKAU_OK ||
        !music_tab_start(&host->tab, host->audio)) {
        printf("cannot start the room in %s\n", folder);
        exit(1);
    }
}

static void stop(test_host* host) {
    EXPECT(host->tab.failures == 0);
    rkau_context_destroy(host->audio);
    rkau_desktop_files_destroy(host->files);
}

/* Runs one update and one render of 10 ms. */
static void step(test_host* host) {
    float frames[2 * BLOCK];
    size_t index;
    music_tab_apply(&host->tab);
    EXPECT(rkau_context_update(host->audio, 0.01f) == RKAU_OK);
    music_tab_read_beat(&host->tab, host->now);
    EXPECT(rkau_context_render(host->audio, frames, BLOCK) == RKAU_OK);
    for (index = 0; index < 2 * (size_t)BLOCK; ++index) {
        host->loudest = fmax(host->loudest, fabs((double)frames[index]));
    }
    host->now += 10 * MS;
}

static void run(test_host* host, int milliseconds) {
    int index;
    for (index = 0; index < milliseconds / 10; ++index) {
        step(host);
    }
}

static rkau_music_beat beat_at(const test_host* host, uint64_t time) {
    rkau_music_beat beat;
    memset(&beat, 0, sizeof(beat));
    beat.struct_size = sizeof(beat);
    EXPECT(rkau_music_get_beat(host->audio, time, &beat) == RKAU_OK);
    return beat;
}

/* Runs up to `offset` seconds after a beat (before it when less than 0), and
 * gives the exact time of that place. */
static uint64_t run_to_beat(test_host* host, double offset) {
    rkau_music_beat beat;
    double length;
    double wait;
    uint64_t target;
    beat = beat_at(host, host->now);
    EXPECT(beat.is_playing == 1);
    if (beat.is_playing == 0) {
        return host->now;
    }
    length = 60.0 / beat.bpm;
    wait = offset - (double)beat.beat_fraction * length;
    while (wait < 0.1) {
        wait += length;
    }
    target = host->now + (uint64_t)(wait * 1e9);
    while (host->now <= target) {
        step(host);
    }
    return target;
}

/* ---- The tests ---- */

/* A button starts the music, and another one changes it at the bar line. */
static void test_sections(const char* folder) {
    static test_host host;
    const music_tab* tab = &host.tab;
    start(&host, folder);
    run(&host, 100);
    EXPECT(strcmp(tab->section, "") == 0);
    EXPECT(strcmp(tab->place_text, "Press Calm, Battle or Victory") == 0);
    EXPECT(tab->lamp_count == 4);
    EXPECT(!tab->lamps[0].lit);
    EXPECT(host.loudest == 0.0);

    music_tab_play(&host.tab, MUSIC_CALM);
    run(&host, 700);
    EXPECT(strcmp(tab->section, "calm") == 0);
    EXPECT(strcmp(tab->next_section, "") == 0);
    EXPECT(strcmp(tab->next_text, "") == 0);
    EXPECT(strcmp(tab->place_text, "Calm, bar 1, 120 BPM") == 0);
    EXPECT(tab->lamps[1].lit);
    EXPECT(!tab->lamps[0].lit);
    EXPECT(host.loudest > 0.01);

    music_tab_play(&host.tab, MUSIC_BATTLE);
    run(&host, 200);
    EXPECT(strcmp(tab->section, "calm") == 0);
    EXPECT(strcmp(tab->next_section, "battle") == 0);
    EXPECT(strcmp(tab->next_text, "Next: Battle, at the bar line") == 0);
    run(&host, 1500);
    EXPECT(strcmp(tab->section, "battle") == 0);
    EXPECT(strcmp(tab->next_text, "") == 0);

    /* The victory plays once, and the calm music follows it. */
    music_tab_play(&host.tab, MUSIC_VICTORY);
    run(&host, 2100);
    EXPECT(strcmp(tab->section, "victory") == 0);
    EXPECT(strcmp(tab->next_text, "Next: Calm, at the end") == 0);
    run(&host, 4100);
    EXPECT(strcmp(tab->section, "calm") == 0);

    /* A press of the button brings it at the next bar line. */
    music_tab_play(&host.tab, MUSIC_VICTORY);
    run(&host, 2100);
    EXPECT(strcmp(tab->section, "victory") == 0);
    music_tab_play(&host.tab, MUSIC_CALM);
    run(&host, 10);
    EXPECT(strcmp(tab->next_text, "Next: Calm, at the bar line") == 0);
    run(&host, 2100);
    EXPECT(strcmp(tab->section, "calm") == 0);

    music_tab_stop(&host.tab);
    run(&host, 1000);
    EXPECT(strcmp(tab->section, "") == 0);
    host.loudest = 0.0;
    run(&host, 1000);
    EXPECT(host.loudest == 0.0);
    stop(&host);
}

/* The light of the beat is brightest on the beat, and then it goes down. */
static void test_lights(const char* folder) {
    static test_host host;
    uint64_t beat_time;
    double glow;
    uint32_t index;
    int lit = -1;
    start(&host, folder);
    music_tab_play(&host.tab, MUSIC_CALM);
    run(&host, 500);
    beat_time = run_to_beat(&host, 0.0);
    music_tab_read_beat(&host.tab, beat_time + MS);
    for (index = 0; index < host.tab.lamp_count; ++index) {
        EXPECT(host.tab.lamps[index].number == (int32_t)index + 1);
        if (host.tab.lamps[index].lit) {
            EXPECT(lit == -1);
            lit = (int)index;
        }
    }
    EXPECT(lit >= 0);
    if (lit >= 0) {
        glow = host.tab.lamps[lit].glow;
        EXPECT(glow > 30.0);
        EXPECT(host.tab.lamps[lit].size > host.tab.lamps[(lit + 1) % 4].size);
        music_tab_read_beat(&host.tab, beat_time + 250 * MS);
        EXPECT(host.tab.lamps[lit].lit);
        EXPECT(host.tab.lamps[lit].glow < glow / 2.0);
    }
    stop(&host);
}

/* More intensity makes the battle louder: more layers play. */
static void test_intensity(const char* folder) {
    static test_host host;
    double low;
    start(&host, folder);
    EXPECT(host.tab.intensity == 50.0);
    music_tab_move_intensity(&host.tab, -80.0);
    EXPECT(host.tab.intensity == 0.0);
    music_tab_play(&host.tab, MUSIC_BATTLE);
    run(&host, 4000);
    host.loudest = 0.0;
    run(&host, 8000);
    low = host.loudest;
    music_tab_move_intensity(&host.tab, 130.0);
    EXPECT(host.tab.intensity == 100.0);
    run(&host, 2000);
    host.loudest = 0.0;
    run(&host, 8000);
    EXPECT(host.loudest > 1.2 * low);
    stop(&host);
}

/* The live sounds of the event `name`. */
static int sounds_of(const test_host* host, const char* name) {
    rkau_debug_voice voices[32];
    uint32_t count = 0;
    uint32_t index;
    int found = 0;
    memset(voices, 0, sizeof(voices));
    voices[0].struct_size = sizeof(voices[0]);
    EXPECT(rkau_debug_get_voices(host->audio, voices, 32, &count) == RKAU_OK);
    for (index = 0; index < count && index < 32; ++index) {
        found += voices[index].event_name_length == strlen(name) &&
                 memcmp(voices[index].event_name, name, strlen(name)) == 0;
    }
    return found;
}

/* Expects the sounds of one press: `answer`, or none when it is NULL. */
static void expect_card_sounds(const test_host* host, const char* answer, int line) {
    static const char* const answers[] = {"card_good", "card_perfect", "card_miss"};
    size_t index;
    expect(sounds_of(host, "card_play") == 1, "one card_play", line);
    for (index = 0; index < sizeof(answers) / sizeof(answers[0]); ++index) {
        const int expected = answer != NULL && strcmp(answer, answers[index]) == 0;
        expect(sounds_of(host, answers[index]) == expected, answers[index], line);
    }
}

#define EXPECT_CARD_SOUNDS(host, answer) expect_card_sounds((host), (answer), __LINE__)

static void press_at(test_host* host, double offset) {
    const uint64_t time = run_to_beat(host, offset);
    /* The game reads the press some milliseconds later. */
    run(host, 20);
    music_tab_press(&host->tab, time);
}

/* The time from the beat tells how good a press of the card is. */
static void test_card(const char* folder) {
    static test_host host;
    const music_tab* tab = &host.tab;
    start(&host, folder);
    run(&host, 100);
    EXPECT(strcmp(tab->verdict, "") == 0);
    music_tab_press(&host.tab, host.now);
    EXPECT(strcmp(tab->verdict, "No music") == 0);
    EXPECT(tab->hit_count == 0);
    EXPECT_CARD_SOUNDS(&host, NULL);

    music_tab_play(&host.tab, MUSIC_BATTLE);
    run(&host, 500);
    press_at(&host, 0.012);
    EXPECT(strcmp(tab->verdict, "Perfect!") == 0);
    EXPECT(strcmp(tab->timing_text, "12 ms late") == 0);
    EXPECT(tab->on_beat);
    EXPECT(tab->combo == 1);
    EXPECT(tab->hit_count == 1);
    EXPECT(tab->hits[0].last);
    EXPECT(fabs(tab->hits[0].place - 52.4) < 0.5);
    EXPECT_CARD_SOUNDS(&host, "card_perfect");
    run(&host, 2000);

    press_at(&host, -0.06);
    EXPECT(strcmp(tab->verdict, "Good") == 0);
    EXPECT(strcmp(tab->timing_text, "60 ms early") == 0);
    EXPECT(tab->on_beat);
    EXPECT(tab->combo == 2);
    EXPECT(tab->hit_count == 2);
    EXPECT(!tab->hits[0].last);
    EXPECT(tab->hits[1].last);
    EXPECT_CARD_SOUNDS(&host, "card_good");
    run(&host, 2000);

    press_at(&host, 0.15);
    EXPECT(strcmp(tab->verdict, "Too late") == 0);
    EXPECT_CARD_SOUNDS(&host, "card_miss");
    EXPECT(!tab->on_beat);
    EXPECT(tab->combo == 0);
    press_at(&host, -0.15);
    EXPECT(strcmp(tab->verdict, "Too early") == 0);
    press_at(&host, 0.0);
    EXPECT(tab->hit_count == MUSIC_TAB_HITS);
    EXPECT(tab->hits[MUSIC_TAB_HITS - 1].last);
    EXPECT(fabs(tab->hits[MUSIC_TAB_HITS - 1].place - 50.0) < 0.5);
    EXPECT(fabs(tab->hits[0].place - 38.0) < 0.5);
    stop(&host);
}

static double correction_ms(const test_host* host) {
    return host->tab.correction * 1000.0;
}

/* The calibration finds how late the player hears the sound, and then a press
 * with the same delay is on the beat. */
static void test_calibration(const char* folder) {
    /* The player presses this time after each beat of the context, once 0.3 s
     * too late. */
    static const double delays[MUSIC_TAB_TAPS] = {0.118, 0.125, 0.12, 0.3, 0.121, 0.11, 0.12, 0.13};
    static test_host host;
    const music_tab* tab = &host.tab;
    int index;
    start(&host, folder);
    music_tab_set_device_delay(&host.tab, 0.02f);
    EXPECT(strcmp(tab->correction_text, "+0 ms") == 0);
    music_tab_play(&host.tab, MUSIC_BATTLE);
    run(&host, 1000);

    music_tab_open_calibration(&host.tab);
    EXPECT(tab->calibrating);
    run(&host, 1000);
    EXPECT(beat_at(&host, host.now).bpm == 75.0);
    for (index = 0; index < MUSIC_TAB_TAPS; ++index) {
        EXPECT(!tab->calibrated);
        EXPECT(tab->tap_count == index);
        EXPECT(!tab->tap_done[index]);
        press_at(&host, delays[index]);
        EXPECT(tab->tap_done[index]);
    }
    EXPECT(tab->calibrating);
    EXPECT(tab->calibrated);
    EXPECT(fabs(correction_ms(&host) - 120.0) < 1.5);
    EXPECT(strcmp(tab->correction_text, "+120 ms") == 0 ||
           strcmp(tab->correction_text, "+121 ms") == 0);
    /* The taps do not play the card, and more taps do nothing. */
    EXPECT(tab->hit_count == 0);
    press_at(&host, 0.2);
    EXPECT(tab->tap_count == MUSIC_TAB_TAPS);
    EXPECT(fabs(correction_ms(&host) - 120.0) < 1.5);

    /* The music from before plays again, and the room uses the correction:
     * the beat of the context is now where the player hears it. */
    music_tab_close_calibration(&host.tab);
    EXPECT(!tab->calibrating);
    run(&host, 2000);
    EXPECT(strcmp(tab->section, "battle") == 0);
    press_at(&host, 0.0);
    EXPECT(strcmp(tab->verdict, "Perfect!") == 0);

    music_tab_reset_correction(&host.tab);
    EXPECT(strcmp(tab->correction_text, "+0 ms") == 0);
    run(&host, 100);
    press_at(&host, 0.12);
    EXPECT(strcmp(tab->verdict, "Too late") == 0);
    stop(&host);
}

/* A new calibration adds to the correction of the last one, and a close with
 * too few presses keeps it. */
static void test_calibration_again(const char* folder) {
    static test_host host;
    int index;
    start(&host, folder);
    music_tab_set_device_delay(&host.tab, 0.02f);
    music_tab_open_calibration(&host.tab);
    run(&host, 1000);
    for (index = 0; index < MUSIC_TAB_TAPS; ++index) {
        press_at(&host, 0.1);
    }
    music_tab_close_calibration(&host.tab);
    /* No music played before, so none plays now. */
    run(&host, 1000);
    EXPECT(beat_at(&host, host.now).is_playing == 0);
    EXPECT(fabs(correction_ms(&host) - 100.0) < 1.5);

    music_tab_open_calibration(&host.tab);
    EXPECT(host.tab.tap_count == 0);
    EXPECT(!host.tab.tap_done[0]);
    EXPECT(!host.tab.calibrated);
    run(&host, 1000);
    press_at(&host, 0.05);
    music_tab_close_calibration(&host.tab);
    EXPECT(fabs(correction_ms(&host) - 100.0) < 1.5);

    /* 50 ms earlier. */
    run(&host, 1000);
    music_tab_open_calibration(&host.tab);
    run(&host, 1000);
    for (index = 0; index < MUSIC_TAB_TAPS; ++index) {
        press_at(&host, -0.05);
    }
    EXPECT(fabs(correction_ms(&host) - 50.0) < 1.5);
    music_tab_close_calibration(&host.tab);
    stop(&host);
}

/* The delay of the output cannot be less than 0: a player who presses early
 * can take away the delay of the device, but no more. */
static void test_calibration_limits(const char* folder) {
    static test_host host;
    int index;
    start(&host, folder);
    music_tab_set_device_delay(&host.tab, 0.02f);
    music_tab_open_calibration(&host.tab);
    /* A press with no beat yet does not count. */
    music_tab_press(&host.tab, host.now);
    EXPECT(host.tab.tap_count == 0);
    run(&host, 1000);
    for (index = 0; index < MUSIC_TAB_TAPS; ++index) {
        press_at(&host, -0.1);
    }
    EXPECT(fabs(correction_ms(&host) + 20.0) < 0.1);
    EXPECT(strcmp(host.tab.correction_text, "-20 ms") == 0);
    stop(&host);
}

/* After the calibration, the music that the player asked for last plays, and
 * not the one that they still hear when the calibration opens. */
static void test_calibration_after_a_change(const char* folder) {
    static test_host host;
    start(&host, folder);
    music_tab_set_device_delay(&host.tab, 0.3f);
    music_tab_play(&host.tab, MUSIC_CALM);
    run(&host, 1500);
    EXPECT(strcmp(host.tab.section, "calm") == 0);
    music_tab_stop(&host.tab);
    run(&host, 50);
    EXPECT(strcmp(host.tab.section, "calm") == 0);
    music_tab_open_calibration(&host.tab);
    run(&host, 1500);
    music_tab_close_calibration(&host.tab);
    run(&host, 2000);
    EXPECT(beat_at(&host, host.now).is_playing == 0);

    /* A section that starts in the same frame, and a close at once. */
    music_tab_play(&host.tab, MUSIC_BATTLE);
    music_tab_open_calibration(&host.tab);
    music_tab_close_calibration(&host.tab);
    music_tab_open_calibration(&host.tab);
    run(&host, 1500);
    music_tab_close_calibration(&host.tab);
    run(&host, 2000);
    EXPECT(strcmp(host.tab.section, "battle") == 0);

    /* Two sections before the player hears the first one. */
    music_tab_stop(&host.tab);
    run(&host, 2000);
    music_tab_play(&host.tab, MUSIC_VICTORY);
    run(&host, 100);
    music_tab_play(&host.tab, MUSIC_CALM);
    run(&host, 100);
    EXPECT(strcmp(host.tab.section, "") == 0);
    music_tab_open_calibration(&host.tab);
    run(&host, 1500);
    music_tab_close_calibration(&host.tab);
    run(&host, 1000);
    EXPECT(strcmp(host.tab.section, "calm") == 0);

    /* A change that the player takes back while they still hear the calm music. */
    music_tab_play(&host.tab, MUSIC_BATTLE);
    while (beat_at(&host, host.now + 280 * MS).section == host.tab.sections[MUSIC_CALM]) {
        step(&host);
    }
    EXPECT(strcmp(host.tab.section, "calm") == 0);
    music_tab_play(&host.tab, MUSIC_CALM);
    run(&host, 20);
    music_tab_open_calibration(&host.tab);
    run(&host, 1500);
    music_tab_close_calibration(&host.tab);
    run(&host, 1000);
    EXPECT(strcmp(host.tab.section, "calm") == 0);

    /* The victory goes on with the calm music. */
    music_tab_play(&host.tab, MUSIC_VICTORY);
    run(&host, 3000);
    EXPECT(strcmp(host.tab.section, "victory") == 0);
    music_tab_open_calibration(&host.tab);
    run(&host, 1500);
    music_tab_close_calibration(&host.tab);
    run(&host, 1000);
    EXPECT(strcmp(host.tab.section, "calm") == 0);

    /* A stop at the end of the victory: the calm music is on its way to the
     * player, but the player wants no music. */
    music_tab_play(&host.tab, MUSIC_VICTORY);
    run(&host, 3000);
    EXPECT(strcmp(host.tab.section, "victory") == 0);
    while (beat_at(&host, host.now + 280 * MS).section == host.tab.sections[MUSIC_VICTORY]) {
        step(&host);
    }
    EXPECT(strcmp(host.tab.section, "victory") == 0);
    music_tab_stop(&host.tab);
    run(&host, 50);
    music_tab_open_calibration(&host.tab);
    run(&host, 1500);
    music_tab_close_calibration(&host.tab);
    run(&host, 1000);
    EXPECT(beat_at(&host, host.now).is_playing == 0);
    stop(&host);
}

/* The presses before a change of the output delay do not fit the ones after
 * it, so the calibration counts again. */
static void test_calibration_starts_again(const char* folder) {
    static test_host host;
    int index;
    start(&host, folder);
    music_tab_open_calibration(&host.tab);
    run(&host, 1000);
    for (index = 0; index < MUSIC_TAB_TAPS; ++index) {
        press_at(&host, 0.1);
    }
    EXPECT(host.tab.calibrated);
    music_tab_reset_correction(&host.tab);
    EXPECT(!host.tab.calibrated);
    EXPECT(host.tab.tap_count == 0);
    EXPECT(!host.tab.tap_done[0]);
    run(&host, 500);
    for (index = 0; index < 5; ++index) {
        press_at(&host, 0.1);
    }
    music_tab_set_device_delay(&host.tab, 0.04f);
    EXPECT(host.tab.tap_count == 0);
    /* The same delay again changes nothing. */
    run(&host, 500);
    press_at(&host, 0.06);
    music_tab_set_device_delay(&host.tab, 0.04f);
    EXPECT(host.tab.tap_count == 1);
    for (index = 1; index < MUSIC_TAB_TAPS; ++index) {
        press_at(&host, 0.06);
    }
    EXPECT(host.tab.calibrated);
    EXPECT(fabs(correction_ms(&host) - 60.0) < 1.5);
    stop(&host);
}

/* A device with a long delay leaves less room for the correction, but it comes
 * back with the next device. */
static void test_correction_with_another_device(const char* folder) {
    static test_host host;
    int index;
    start(&host, folder);
    music_tab_set_device_delay(&host.tab, 0.02f);
    music_tab_open_calibration(&host.tab);
    run(&host, 1000);
    for (index = 0; index < MUSIC_TAB_TAPS; ++index) {
        press_at(&host, 0.3);
    }
    EXPECT(strcmp(host.tab.correction_text, "+300 ms") == 0);
    music_tab_set_device_delay(&host.tab, 0.9f);
    EXPECT(strcmp(host.tab.correction_text, "+100 ms") == 0);
    music_tab_set_device_delay(&host.tab, 0.02f);
    EXPECT(strcmp(host.tab.correction_text, "+300 ms") == 0);
    stop(&host);
}

/* The page under the calibration does not change, also when the player still
 * holds its range. */
static void test_calibration_keeps_the_intensity(const char* folder) {
    static test_host host;
    start(&host, folder);
    music_tab_open_calibration(&host.tab);
    run(&host, 100);
    host.tab.intensity = 100.0;
    run(&host, 100);
    EXPECT(host.tab.intensity == 50.0);
    host.tab.intensity = 100.0;
    music_tab_close_calibration(&host.tab);
    run(&host, 100);
    EXPECT(host.tab.intensity == 50.0);
    host.tab.intensity = 80.0;
    run(&host, 100);
    EXPECT(host.tab.intensity == 80.0);
    stop(&host);
}

/* The keys of the sections do nothing while the calibration is open: they would
 * end its metronome. */
static void test_calibration_keeps_its_metronome(const char* folder) {
    static test_host host;
    start(&host, folder);
    music_tab_open_calibration(&host.tab);
    run(&host, 500);
    music_tab_play(&host.tab, MUSIC_BATTLE);
    run(&host, 4000);
    EXPECT(beat_at(&host, host.now).bpm == 75.0);
    music_tab_stop(&host.tab);
    run(&host, 1000);
    EXPECT(beat_at(&host, host.now).is_playing == 1);
    music_tab_open_calibration(&host.tab);
    music_tab_close_calibration(&host.tab);
    music_tab_close_calibration(&host.tab);
    run(&host, 1000);
    EXPECT(beat_at(&host, host.now).is_playing == 0);
    stop(&host);
}

/* ---- The room around the tab ---- */

static void run_room(test_host* host, room_state* room, int milliseconds) {
    float frames[2 * BLOCK];
    int index;
    for (index = 0; index < milliseconds / 10; ++index) {
        room_update(room, 0.01f);
        EXPECT(rkau_context_render(host->audio, frames, BLOCK) == RKAU_OK);
        host->now += 10 * MS;
    }
}

static void start_room(test_host* host, room_state* room, const char* folder) {
    rkau_debug_desc debug;
    start(host, folder);
    memset(room, 0, sizeof(*room));
    room->clock.now = read_clock;
    room->clock.user_data = &host->now;
    memset(&debug, 0, sizeof(debug));
    debug.struct_size = sizeof(debug);
    debug.flags = RKAU_DEBUG_ALL;
    debug.clock = room->clock;
    EXPECT(rkau_debug_enable(host->audio, &debug) == RKAU_OK);
    EXPECT(room_start(room, host->audio));
}

/* The music loop of the Sounds tab and the interactive music never play
 * together. */
static void test_one_music_at_a_time(const char* folder) {
    static test_host host;
    static room_state room;
    start_room(&host, &room, folder);
    room_do(&room, ROOM_TOGGLE_MUSIC);
    run_room(&host, &room, 500);
    EXPECT(room.music != 0);
    room_do(&room, ROOM_MUSIC_CALM);
    run_room(&host, &room, 500);
    EXPECT(!room.music_on);
    EXPECT(room.music == 0);
    EXPECT(strcmp(room.tab.section, "calm") == 0);
    room_do(&room, ROOM_TOGGLE_MUSIC);
    run_room(&host, &room, 1000);
    EXPECT(room.music != 0);
    EXPECT(strcmp(room.tab.section, "") == 0);
    EXPECT(room.failures == 0);
    stop(&host);
}

/* While the calibration is open, only its own controls work, and the music
 * loop comes back after it. */
static void test_calibration_covers_the_room(const char* folder) {
    static test_host host;
    static room_state room;
    start_room(&host, &room, folder);
    room_do(&room, ROOM_TOGGLE_MUSIC);
    run_room(&host, &room, 500);
    room_do(&room, ROOM_TOGGLE_CALIBRATION);
    EXPECT(room.music_page);
    run_room(&host, &room, 1000);
    EXPECT(room.music == 0);
    room_do(&room, ROOM_MUSIC_BATTLE);
    room_do(&room, ROOM_TOGGLE_MUSIC);
    room_do(&room, ROOM_TOGGLE_WALK);
    room_do(&room, ROOM_SWITCH_TAB);
    EXPECT(!room.music_on);
    EXPECT(!room.walking);
    EXPECT(room.music_page);
    room.press_time = host.now;
    room_do(&room, ROOM_PRESS_BEAT);
    EXPECT(room.tab.tap_count == 1);
    room_do(&room, ROOM_TOGGLE_CALIBRATION);
    run_room(&host, &room, 500);
    EXPECT(room.music_on);
    EXPECT(room.music != 0);
    EXPECT(room.failures == 0);
    stop(&host);
}

static double bus_level(const test_host* host, const char* name) {
    rkau_debug_bus_levels levels;
    rkau_bus_id bus = 0;
    memset(&levels, 0, sizeof(levels));
    levels.struct_size = sizeof(levels);
    EXPECT(rkau_bus_find(host->audio, name, strlen(name), &bus) == RKAU_OK);
    EXPECT(rkau_debug_get_bus_levels(host->audio, bus, &levels) == RKAU_OK);
    return (double)levels.peak[0];
}

/* The player hears only the metronome in the calibration: the game waits, and
 * the volume of the music and "Pause game" do not change the metronome. */
static void test_calibration_is_quiet(const char* folder) {
    static test_host host;
    static room_state room;
    float frames[2 * BLOCK];
    double loudest = 0.0;
    int index;
    size_t frame;
    start_room(&host, &room, folder);
    room_do(&room, ROOM_TOGGLE_MOVE);
    room_do(&room, ROOM_TOGGLE_PAUSE);
    room.volumes[0].position = 0.0;
    run_room(&host, &room, 1000);
    room_do(&room, ROOM_TOGGLE_CALIBRATION);
    run_room(&host, &room, 1000);
    for (index = 0; index < 100; ++index) {
        room_update(&room, 0.01f);
        EXPECT(rkau_context_render(host.audio, frames, BLOCK) == RKAU_OK);
        host.now += 10 * MS;
        for (frame = 0; frame < 2 * (size_t)BLOCK; ++frame) {
            loudest = fmax(loudest, fabs((double)frames[frame]));
        }
    }
    EXPECT(loudest > 0.05);
    room_do(&room, ROOM_TOGGLE_CALIBRATION);
    room_do(&room, ROOM_TOGGLE_PAUSE);
    run_room(&host, &room, 1000);
    EXPECT(bus_level(&host, "game") > 0.001);
    room_do(&room, ROOM_PLAY_LINE);
    run_room(&host, &room, 300);
    EXPECT(bus_level(&host, "dialog") > 0.001);
    room_do(&room, ROOM_TOGGLE_CALIBRATION);
    run_room(&host, &room, 5000);
    EXPECT(bus_level(&host, "game") == 0.0);
    EXPECT(bus_level(&host, "dialog") == 0.0);
    EXPECT(room.line != 0);
    room_do(&room, ROOM_TOGGLE_CALIBRATION);
    run_room(&host, &room, 300);
    EXPECT(bus_level(&host, "game") > 0.001);
    EXPECT(bus_level(&host, "dialog") > 0.001);
    EXPECT(room.failures == 0);
    stop(&host);
}

/* Loads `events` as the changed events.toml, as the host does. */
static void reload_events(test_host* host, room_state* room, const char* events) {
    host->events = events;
    EXPECT(rkau_file_changed(host->audio, "events.toml", 11) == RKAU_OK);
    room_show_reload(room, "events.toml", 11, 1);
}

/* The layers of the battle that are silent: two with no intensity. */
static int silent_layers(const test_host* host) {
    rkau_debug_voice voices[16];
    uint32_t count = 0;
    uint32_t index;
    int silent = 0;
    memset(voices, 0, sizeof(voices));
    voices[0].struct_size = sizeof(voices[0]);
    EXPECT(rkau_debug_get_voices(host->audio, voices, 16, &count) == RKAU_OK);
    for (index = 0; index < count && index < 16; ++index) {
        silent += voices[index].loudness_db < -90.0f;
    }
    return silent;
}

/* With no music in the event file for a moment, only a play of it is a failed
 * call. When the music is back, it has the intensity of the range. */
static void test_reload_keeps_the_intensity(const char* folder) {
    static test_host host;
    static room_state room;
    const char* no_music = "[events.other]\nsounds = [\"sounds/ui_tick.ogg\"]\n";
    start_room(&host, &room, folder);
    room_do(&room, ROOM_MUSIC_BATTLE);
    run_room(&host, &room, 1000);
    reload_events(&host, &room, no_music);
    room.tab.intensity = 0.0;
    run_room(&host, &room, 500);
    EXPECT(room.failures == 0);
    room_do(&room, ROOM_MUSIC_CALM);
    run_room(&host, &room, 100);
    EXPECT(room.failures == 1);
    reload_events(&host, &room, NULL);
    room.failures = 0;
    room_do(&room, ROOM_MUSIC_STOP);
    run_room(&host, &room, 1000);
    room_do(&room, ROOM_MUSIC_BATTLE);
    run_room(&host, &room, 3000);
    EXPECT(silent_layers(&host) == 2);

    /* The range did not move while the music was gone. */
    reload_events(&host, &room, no_music);
    run_room(&host, &room, 500);
    reload_events(&host, &room, NULL);
    room_do(&room, ROOM_MUSIC_BATTLE);
    run_room(&host, &room, 5000);
    EXPECT(strcmp(room.tab.section, "battle") == 0);
    EXPECT(silent_layers(&host) == 2);
    EXPECT(room.failures == 0);
    stop(&host);
}

/* The press sound of the card in room.css is a press on the beat. */
static void test_press_sound(const char* folder) {
    static test_host host;
    static room_state room;
    rkui_sound sound;
    start_room(&host, &room, folder);
    memset(&sound, 0, sizeof(sound));
    sound.struct_size = sizeof(sound);
    sound.event = RKUI_SOUND_PRESS;
    sound.name = ROOM_BEAT_PRESS;
    sound.name_length = strlen(ROOM_BEAT_PRESS);
    room_do(&room, ROOM_MUSIC_BATTLE);
    run_room(&host, &room, 1000);
    room.press_time = host.now;
    room_play_ui_sound(&room, &sound);
    EXPECT(room.tab.hit_count == 1);
    EXPECT(strcmp(room.ui_sounds, ROOM_BEAT_PRESS) == 0);
    EXPECT(room.file_problems == 0);
    EXPECT(room.failures == 0);
    stop(&host);
}

int main(int argc, char** argv) {
    if (argc != 2) {
        printf("usage: music_tab_test FOLDER\n");
        return 2;
    }
    test_sections(argv[1]);
    test_lights(argv[1]);
    test_intensity(argv[1]);
    test_card(argv[1]);
    test_calibration(argv[1]);
    test_calibration_again(argv[1]);
    test_calibration_limits(argv[1]);
    test_calibration_after_a_change(argv[1]);
    test_calibration_starts_again(argv[1]);
    test_correction_with_another_device(argv[1]);
    test_calibration_keeps_the_intensity(argv[1]);
    test_calibration_keeps_its_metronome(argv[1]);
    test_one_music_at_a_time(argv[1]);
    test_calibration_covers_the_room(argv[1]);
    test_calibration_is_quiet(argv[1]);
    test_reload_keeps_the_intensity(argv[1]);
    test_press_sound(argv[1]);
    if (failures != 0) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("all Music tab tests passed\n");
    return 0;
}
