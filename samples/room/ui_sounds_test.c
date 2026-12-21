/* Tests the link from the sounds of Rakit UI to the sound events of Rakit
 * Audio: a name in room.css plays the event with that name, and a name with
 * no event shows a problem in the hot reload panel until a file loads again.
 * It calls room.c with an audio context, but no audio device and no UI. */

#include "c_heap_allocator.h"
#include "rakit_audio_debug.h"
#include "room.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

static void expect(int passed, const char* what, int line) {
    if (!passed) {
        printf("ui_sounds_test.c:%d: failed: %s\n", line, what);
        ++failures;
    }
}

#define EXPECT(condition) expect((condition), #condition, __LINE__)

/* ---- The host of the audio context ---- */

static const char both_events[] = "[events.ui_press]\nsounds = [\"press.wav\"]\n"
                                  "[events.ui_tick]\nsounds = [\"press.wav\"]\n";
static const char press_event[] = "[events.ui_press]\nsounds = [\"press.wav\"]\n";

/* 8 mono 16-bit samples at 48,000 Hz. */
static const unsigned char press_wav[] = {
    'R', 'I', 'F', 'F', 52,  0,   0, 0,  'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16,  0,   0,   0,
    1,   0,   1,   0,   128, 187, 0, 0,  0,   119, 1,   0,   2,   0,   16,  0,   'd', 'a', 't', 'a',
    16,  0,   0,   0,   0,   16,  0, 16, 0,   16,  0,   16,  0,   16,  0,   16,  0,   16,  0,   16};

/* The user data is the text of events.toml. */
static rkau_result load(void* user_data, const char* path, size_t path_length,
                        const void** out_data, size_t* out_size) {
    if (path_length == 11 && memcmp(path, "events.toml", 11) == 0) {
        *out_data = *(const char**)user_data;
        *out_size = strlen(*(const char**)user_data);
        return RKAU_OK;
    }
    *out_data = press_wav;
    *out_size = sizeof(press_wav);
    return RKAU_OK;
}

static void release(void* user_data, const void* data, size_t size) {
    (void)user_data;
    (void)data;
    (void)size;
}

static rkau_context* make_audio(const char** events) {
    rkau_context* audio = NULL;
    rkau_context_desc desc;
    memset(&desc, 0, sizeof(desc));
    desc.struct_size = sizeof(desc);
    desc.version = RKAU_VERSION;
    desc.sample_rate = 48000;
    desc.channel_count = 2;
    desc.allocator.allocate = c_heap_allocate;
    desc.allocator.deallocate = c_heap_deallocate;
    desc.files.user_data = (void*)events;
    desc.files.load = load;
    desc.files.release = release;
    if (rkau_context_create(&desc, &audio) != RKAU_OK ||
        rkau_event_file_load(audio, "events.toml", 11) != RKAU_OK) {
        printf("cannot make the audio context\n");
        exit(1);
    }
    return audio;
}

/* ---- The tests ---- */

/* The UI asks for the sound `name`. */
static void ask(room_state* room, const char* name) {
    rkui_sound sound;
    memset(&sound, 0, sizeof(sound));
    sound.struct_size = sizeof(sound);
    sound.event = RKUI_SOUND_PRESS;
    sound.name = name;
    sound.name_length = strlen(name);
    room_play_ui_sound(room, &sound);
}

/* The number of live instances of the event `name`. */
static int instances_of(rkau_context* audio, const char* name) {
    rkau_debug_voice voices[4];
    uint32_t count = 0;
    uint32_t index;
    int found = 0;
    memset(voices, 0, sizeof(voices));
    voices[0].struct_size = sizeof(voices[0]);
    EXPECT(rkau_debug_get_voices(audio, voices, 4, &count) == RKAU_OK);
    for (index = 0; index < count && index < 4; ++index) {
        found += voices[index].event_name_length == strlen(name) &&
                 memcmp(voices[index].event_name, name, strlen(name)) == 0;
    }
    return found;
}

/* The name of the UI sound is the name of the event. */
static void test_name_plays_its_event(void) {
    static room_state room;
    const char* events = both_events;
    memset(&room, 0, sizeof(room));
    room.audio = make_audio(&events);
    ask(&room, "ui_press");
    EXPECT(strcmp(room.ui_sounds, "ui_press") == 0);
    EXPECT(instances_of(room.audio, "ui_press") == 1);
    EXPECT(instances_of(room.audio, "ui_tick") == 0);
    ask(&room, "ui_tick");
    EXPECT(strcmp(room.ui_sounds, "ui_press ui_tick") == 0);
    EXPECT(instances_of(room.audio, "ui_press") == 1);
    EXPECT(instances_of(room.audio, "ui_tick") == 1);
    EXPECT(room.failures == 0);
    EXPECT(room.file_problems == 0);
    rkau_context_destroy(room.audio);
}

/* A name with no event plays nothing and shows a problem, which goes when a
 * file loads again: the name can be wrong in room.css or in events.toml. */
static void test_name_with_no_event(void) {
    static room_state room;
    const char* events = press_event;
    memset(&room, 0, sizeof(room));
    room.audio = make_audio(&events);
    ask(&room, "ui_tick");
    EXPECT(strcmp(room.ui_sounds, "") == 0);
    EXPECT(instances_of(room.audio, "ui_press") == 0);
    EXPECT(room.failures == 0);
    EXPECT(room.file_problems == 1);
    EXPECT(strcmp(room.problem, "Warning: room.css names the sound \"ui_tick\", but events.toml "
                                "has no event with that name.") == 0);
    room_show_reload(&room, "mix.toml", 8, 1);
    EXPECT(strstr(room.problem, "ui_tick") != NULL);
    room_show_reload(&room, "events.toml", 11, 0);
    EXPECT(strstr(room.problem, "ui_tick") != NULL);
    room_show_reload(&room, ROOM_UI_FILES, sizeof(ROOM_UI_FILES) - 1, 1);
    EXPECT(strcmp(room.problem, "No problems") == 0);
    rkau_context_destroy(room.audio);
}

/* Each name with no event keeps its problem until a load. */
static void test_two_names_with_no_event(void) {
    static room_state room;
    const char* events = press_event;
    memset(&room, 0, sizeof(room));
    room.audio = make_audio(&events);
    ask(&room, "ui_tick");
    ask(&room, "ui_hover");
    ask(&room, "ui_tick");
    EXPECT(strstr(room.problem, "ui_tick") != NULL);
    EXPECT(strstr(room.problem, "(and 1 more problem)") != NULL);
    room_show_reload(&room, "events.toml", 11, 1);
    EXPECT(strcmp(room.problem, "No problems") == 0);
    rkau_context_destroy(room.audio);
}

/* A long name is cut in the panel, but not inside a UTF-8 character: the UI
 * refuses text that is not valid UTF-8. */
static void test_long_name(void) {
    static room_state room;
    const char* events = press_event;
    /* 59 bytes, then characters of 2 bytes (Cyrillic). */
    static const char name[] = "12345678901234567890123456789012345678901234567890123456789"
                               "\xD1\x82\xD1\x82\xD1\x82";
    memset(&room, 0, sizeof(room));
    room.audio = make_audio(&events);
    ask(&room, name);
    EXPECT(strstr(room.problem,
                  "\"12345678901234567890123456789012345678901234567890123456789\"") != NULL);
    rkau_context_destroy(room.audio);
}

/* A saved events.toml changes the events that the names play. */
static void test_hot_reload_of_the_events(void) {
    static room_state room;
    const char* events = press_event;
    memset(&room, 0, sizeof(room));
    room.audio = make_audio(&events);
    ask(&room, "ui_tick");
    EXPECT(strcmp(room.ui_sounds, "") == 0);
    events = both_events;
    EXPECT(rkau_file_changed(room.audio, "events.toml", 11) == RKAU_OK);
    room_show_reload(&room, "events.toml", 11, 1);
    EXPECT(strcmp(room.problem, "No problems") == 0);
    ask(&room, "ui_tick");
    EXPECT(strcmp(room.ui_sounds, "ui_tick") == 0);
    /* The event goes away again. */
    events = press_event;
    EXPECT(rkau_file_changed(room.audio, "events.toml", 11) == RKAU_OK);
    ask(&room, "ui_tick");
    EXPECT(strcmp(room.ui_sounds, "ui_tick") == 0);
    EXPECT(strstr(room.problem, "ui_tick") != NULL);
    EXPECT(room.failures == 0);
    rkau_context_destroy(room.audio);
}

int main(void) {
    test_name_plays_its_event();
    test_name_with_no_event();
    test_two_names_with_no_event();
    test_long_name();
    test_hot_reload_of_the_events();
    if (failures != 0) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("all UI sound tests passed\n");
    return 0;
}
