/*
 * The Music tab of the sound test room, with no SDL: the sections and the
 * intensity of the interactive music, the lights of the beat, the card that
 * the player plays on the beat, and the calibration.
 *
 * It is a part of the room (room.h): room_start, room_do and room_update
 * call these functions.
 */
#ifndef RAKIT_AUDIO_SAMPLE_MUSIC_TAB_H
#define RAKIT_AUDIO_SAMPLE_MUSIC_TAB_H

#include "rakit_audio.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The lights of the beat, at most: a bar can have 16 beats. */
#define MUSIC_TAB_LAMPS 16
/* The last presses that the timing strip shows. */
#define MUSIC_TAB_HITS 4
/* The presses of a calibration. */
#define MUSIC_TAB_TAPS 8

/* The sections of the music, in the order of their buttons. */
typedef enum music_section {
    MUSIC_CALM,
    MUSIC_BATTLE,
    MUSIC_VICTORY,
    MUSIC_SECTIONS
} music_section;

/* A light of the beat: its number and its size and glow in CSS px. */
typedef struct music_lamp {
    int32_t number;
    bool lit;
    double size;
    double glow;
} music_lamp;

/* A press on the timing strip: its place in percent of the strip. */
typedef struct music_hit {
    double place;
    bool last;
} music_hit;

typedef struct music_tab {
    /* The controls: the UI writes the intensity, from 0 to 100. */
    double intensity;

    /* The values that the UI shows. The names of the sections are empty
     * with no music. */
    char section[12];
    char next_section[12];
    char place_text[64];
    char next_text[64];
    music_lamp lamps[MUSIC_TAB_LAMPS];
    uint32_t lamp_count;
    /* The last press of the card: "Perfect!", "Good", "Too early", ... */
    char verdict[24];
    char timing_text[48];
    bool on_beat;
    int32_t combo;
    music_hit hits[MUSIC_TAB_HITS];
    uint32_t hit_count;
    /* The calibration: its screen shows over the page while it is open. */
    bool calibrating;
    bool calibrated;
    bool tap_done[MUSIC_TAB_TAPS];
    int32_t tap_count;
    char correction_text[24];

    /* Failed calls of the C API, and the name of the last one. */
    int failures;
    const char* failed_call;

    /* The rest is the state of the tab. */
    rkau_context* audio;
    rkau_music_id fight;
    rkau_music_section_id sections[MUSIC_SECTIONS];
    rkau_param_id intensity_param;
    double intensity_applied;
    rkau_music_id metronome;
    rkau_event_id card_play;
    rkau_event_id card_good;
    rkau_event_id card_perfect;
    rkau_event_id card_miss;
    /* The section of the last play, or 0 before the first one. */
    rkau_music_section_id played_section;
    /* The section that the player wants, or 0 after a stop: the one of the last
     * play, or the calm music after a victory. The beat does not tell it: the
     * player hears a change only after the output delay. */
    rkau_music_section_id wanted_section;
    /* The section that plays again after the calibration, or 0. */
    rkau_music_section_id section_after;
    /* The intensity from before the calibration. */
    double intensity_after;
    double taps[MUSIC_TAB_TAPS];
    /* The two parts of the output delay, in seconds: the one that the audio
     * device tells, and the correction that the calibration found. The context
     * uses less of the correction when their sum is not from 0 to
     * RKAU_MAX_OUTPUT_DELAY. */
    double device_delay;
    double correction;
} music_tab;

/* Sets the controls to their start values and finds the music and the events
 * of events.toml. Gives 0 on failure. */
int music_tab_start(music_tab* tab, rkau_context* audio);

/* Finds the section `name` of `length` bytes. Gives MUSIC_SECTIONS for no
 * section. */
music_section music_tab_find_section(const char* name, size_t length);

/* Plays a section of the music, or changes to it at the next bar line. */
void music_tab_play(music_tab* tab, music_section section);

/* Fades the music out. */
void music_tab_stop(music_tab* tab);

/* Moves the intensity by `change`, from 0 to 100. */
void music_tab_move_intensity(music_tab* tab, double change);

/* A press of the player at `time` of the clock of the context: a tap of the
 * calibration while it is open, else a play of the card. */
void music_tab_press(music_tab* tab, uint64_t time);

/* Opens the calibration: the metronome takes the place of the music. */
void music_tab_open_calibration(music_tab* tab);

/* Closes the calibration, and the music from before it plays again. With
 * fewer presses than MUSIC_TAB_TAPS, the correction does not change. */
void music_tab_close_calibration(music_tab* tab);

/* Sets the correction back to 0. The presses of the calibration start again,
 * because the old ones were for the old correction. */
void music_tab_reset_correction(music_tab* tab);

/* Tells the delay of the audio device in seconds. A new delay starts the
 * presses of the calibration again. */
void music_tab_set_device_delay(music_tab* tab, float seconds);

/* Applies the intensity. Call it before rkau_context_update. */
void music_tab_apply(music_tab* tab);

/* Reads the beat at `now`, the time of the clock of the context, for the
 * lights and the texts. Call it after rkau_context_update. */
void music_tab_read_beat(music_tab* tab, uint64_t now);

#ifdef __cplusplus
}
#endif

#endif /* RAKIT_AUDIO_SAMPLE_MUSIC_TAB_H */
