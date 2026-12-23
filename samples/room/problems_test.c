/* Tests the problems of the hot reload panel of the sound test room: each
 * file keeps its last problem until it loads again with no problem. It calls
 * room.c with no audio context and no UI. */

#include "room.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void expect_text(const room_state* room, const char* expected, int line) {
    if (strcmp(room->problem, expected) != 0) {
        printf("problems_test.c:%d: the panel shows \"%s\", not \"%s\"\n", line, room->problem,
               expected);
        ++failures;
    }
}

#define EXPECT_PANEL(room, text) expect_text((room), (text), __LINE__)

static void report(room_state* room, const char* source, const char* file, uint32_t line,
                   const char* message) {
    rkau_diagnostic diagnostic;
    memset(&diagnostic, 0, sizeof(diagnostic));
    diagnostic.struct_size = sizeof(diagnostic);
    diagnostic.severity = RKAU_SEVERITY_ERROR;
    diagnostic.file = file;
    diagnostic.file_length = strlen(file);
    diagnostic.line = line;
    diagnostic.column = 1;
    diagnostic.message = message;
    diagnostic.message_length = strlen(message);
    room_show_problem(room, source, strlen(source), &diagnostic);
}

static void reload(room_state* room, const char* source, int loaded) {
    room_show_reload(room, source, strlen(source), loaded);
}

/* A file with an error keeps its problem while an other file loads again. */
static void test_other_file_keeps_its_problem(void) {
    static room_state room;
    memset(&room, 0, sizeof(room));
    report(&room, "events.toml", "events.toml", 74, "expected ']'");
    reload(&room, "events.toml", 0);
    EXPECT_PANEL(&room, "Error: events.toml:74:1: expected ']'");
    reload(&room, "mix.toml", 1);
    EXPECT_PANEL(&room, "Error: events.toml:74:1: expected ']'");
    reload(&room, "events.toml", 1);
    EXPECT_PANEL(&room, "No problems");
}

/* A load with a new problem keeps that problem. */
static void test_load_with_a_problem_keeps_it(void) {
    static room_state room;
    memset(&room, 0, sizeof(room));
    report(&room, "mix.toml", "mix.toml", 3, "unknown key");
    reload(&room, "mix.toml", 1);
    EXPECT_PANEL(&room, "Error: mix.toml:3:1: unknown key");
}

/* A sound file that loads again clears the warning that names it. */
static void test_sound_file_clears_its_warning(void) {
    static room_state room;
    memset(&room, 0, sizeof(room));
    report(&room, "events.toml", "events.toml", 58,
           "the host cannot give the sound file 'sounds/drone.ogg'");
    reload(&room, "mix.toml", 1);
    reload(&room, "sounds/music.ogg", 1);
    EXPECT_PANEL(&room,
                 "Error: events.toml:58:1: the host cannot give the sound file 'sounds/drone.ogg'");
    reload(&room, "sounds/drone.ogg", 1);
    EXPECT_PANEL(&room, "No problems");
}

/* The number of bars in events.toml can be wrong for a sound file, so a load of
 * events.toml clears that warning of the sound file. */
static void test_events_clear_the_warning_of_the_bars(void) {
    static room_state room;
    const char* warning =
        "the stream has fewer frames than the bars of its section; the rest of the section is "
        "silent";
    memset(&room, 0, sizeof(room));
    report(&room, "sounds/calm.ogg", "sounds/calm.ogg", 0, warning);
    reload(&room, "mix.toml", 1);
    reload(&room, "mix.toml", 1);
    EXPECT_PANEL(&room,
                 "Error: calm.ogg:0:1: the stream has fewer frames than the bars of its section; "
                 "the rest of the section is silent");
    reload(&room, "events.toml", 1);
    EXPECT_PANEL(&room, "No problems");
    report(&room, "sounds/calm.ogg", "sounds/calm.ogg", 0, "not a sound file");
    reload(&room, "mix.toml", 1);
    reload(&room, "events.toml", 1);
    EXPECT_PANEL(&room, "Error: calm.ogg:0:1: not a sound file");
}

/* The panel shows the first problem, the count of the others, the file
 * name with no folder and the first line of the message. */
static void test_panel_text(void) {
    static room_state room;
    memset(&room, 0, sizeof(room));
    report(&room, "room.html or room.css", "/home/a/room/room.css", 2,
           "unknown property\n  colr: red;");
    reload(&room, "room.html or room.css", 1);
    EXPECT_PANEL(&room, "Error: room.css:2:1: unknown property");
    report(&room, "events.toml", "events.toml", 1, "bad");
    report(&room, "mix.toml", "mix.toml", 1, "bad");
    EXPECT_PANEL(&room, "Error: room.css:2:1: unknown property (and 2 more problems)");
    if (room.file_problems != 3) {
        printf("problems_test.c:%d: file_problems is %d, not 3\n", __LINE__, room.file_problems);
        ++failures;
    }
}

int main(void) {
    test_other_file_keeps_its_problem();
    test_load_with_a_problem_keeps_it();
    test_sound_file_clears_its_warning();
    test_events_clear_the_warning_of_the_bars();
    test_panel_text();
    if (failures != 0) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("all problem tests passed\n");
    return 0;
}
