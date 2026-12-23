/*
 * The Music tab of the sound test room (music_tab.h).
 */
#include "music_tab.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How far from the beat a press can be, in seconds. */
#define PERFECT_SECONDS 0.04
#define GOOD_SECONDS 0.08
/* The time from the beat at each end of the timing strip. */
#define STRIP_SECONDS 0.25
/* The fade of a stop, in seconds. */
#define STOP_SECONDS 0.5f
#define CALIBRATION_FADE_SECONDS 0.1f
/* The size of a light in CSS px, and what the light of the beat adds. */
#define LAMP_SIZE 54.0
#define LAMP_GROWTH 20.0
#define LAMP_GLOW 36.0
/* The lights with no music. */
#define DEFAULT_BEATS 4

static const struct {
    const char* name;
    const char* title;
} section_names[MUSIC_SECTIONS] = {{"calm", "Calm"}, {"battle", "Battle"}, {"victory", "Victory"}};

static double clamp(double value, double low, double high) {
    return value < low ? low : (value > high ? high : value);
}

/* Counts a failed call of the C API. */
static void check(music_tab* tab, rkau_result result, const char* what) {
    if (result != RKAU_OK) {
        ++tab->failures;
        tab->failed_call = what;
    }
}

static void set_text(char* out, size_t capacity, const char* text) {
    snprintf(out, capacity, "%s", text);
}

/* The index of a section in section_names, or MUSIC_SECTIONS for no section
 * and for the metronome. */
static int section_index(const music_tab* tab, rkau_music_section_id section) {
    int index = 0;
    while (index < MUSIC_SECTIONS && (section == 0 || tab->sections[index] != section)) {
        ++index;
    }
    return index;
}

static rkau_music_beat read_beat(music_tab* tab, uint64_t time) {
    rkau_music_beat beat;
    memset(&beat, 0, sizeof(beat));
    beat.struct_size = sizeof(beat);
    check(tab, rkau_music_get_beat(tab->audio, time, &beat), "read the beat");
    return beat;
}

/* ---- Start ---- */

static int find_event(music_tab* tab, const char* name, rkau_event_id* out_event) {
    return rkau_event_find(tab->audio, name, strlen(name), out_event) == RKAU_OK;
}

/* The output delay with a correction of `seconds`, from 0 to the limit of the
 * context. */
static double delay_with(const music_tab* tab, double seconds) {
    return clamp(tab->device_delay + seconds, 0.0, (double)RKAU_MAX_OUTPUT_DELAY);
}

static void apply_delay(music_tab* tab) {
    const double delay = delay_with(tab, tab->correction);
    snprintf(tab->correction_text, sizeof(tab->correction_text), "%+ld ms",
             lround((delay - tab->device_delay) * 1000.0));
    check(tab, rkau_context_set_output_delay(tab->audio, (float)delay), "set the output delay");
}

static void clear_taps(music_tab* tab) {
    tab->calibrated = false;
    tab->tap_count = 0;
    memset(tab->tap_done, 0, sizeof(tab->tap_done));
}

int music_tab_start(music_tab* tab, rkau_context* audio) {
    size_t index;
    memset(tab, 0, sizeof(*tab));
    tab->audio = audio;
    tab->intensity = 50.0;
    tab->intensity_applied = -1.0;
    if (rkau_music_find(audio, "fight", 5, &tab->fight) != RKAU_OK ||
        rkau_music_find(audio, "metronome", 9, &tab->metronome) != RKAU_OK ||
        rkau_param_find(audio, "intensity", 9, &tab->intensity_param) != RKAU_OK ||
        !find_event(tab, "card_play", &tab->card_play) ||
        !find_event(tab, "card_good", &tab->card_good) ||
        !find_event(tab, "card_perfect", &tab->card_perfect) ||
        !find_event(tab, "card_miss", &tab->card_miss)) {
        return 0;
    }
    for (index = 0; index < MUSIC_SECTIONS; ++index) {
        if (rkau_music_find_section(audio, tab->fight, section_names[index].name,
                                    strlen(section_names[index].name),
                                    &tab->sections[index]) != RKAU_OK) {
            return 0;
        }
    }
    apply_delay(tab);
    return 1;
}

/* ---- The music ---- */

static void play_section(music_tab* tab, rkau_music_section_id section) {
    tab->played_section = section;
    tab->wanted_section = section;
    check(tab, rkau_music_play(tab->audio, tab->fight, section), "play the music");
}

music_section music_tab_find_section(const char* name, size_t length) {
    int index = 0;
    while (index < MUSIC_SECTIONS && (strlen(section_names[index].name) != length ||
                                      memcmp(section_names[index].name, name, length) != 0)) {
        ++index;
    }
    return (music_section)index;
}

void music_tab_play(music_tab* tab, music_section section) {
    if (!tab->calibrating) {
        play_section(tab, tab->sections[section]);
    }
}

void music_tab_stop(music_tab* tab) {
    if (!tab->calibrating) {
        tab->wanted_section = 0;
        check(tab, rkau_music_stop(tab->audio, STOP_SECONDS), "stop the music");
    }
}

void music_tab_move_intensity(music_tab* tab, double change) {
    tab->intensity = clamp(tab->intensity + change, 0.0, 100.0);
}

void music_tab_apply(music_tab* tab) {
    rkau_music_id fight = 0;
    /* The player can still hold the range that is under the calibration. */
    if (tab->calibrating) {
        tab->intensity = tab->intensity_after;
    }
    if (tab->intensity == tab->intensity_applied) {
        return;
    }
    /* A saved events.toml can have no music for a moment: the intensity waits
     * until the music is back. */
    if (rkau_music_find(tab->audio, "fight", 5, &fight) != RKAU_OK) {
        return;
    }
    tab->intensity_applied = tab->intensity;
    check(tab,
          rkau_music_set_param(tab->audio, tab->fight, tab->intensity_param,
                               (float)(clamp(tab->intensity, 0.0, 100.0) / 100.0)),
          "set the intensity");
}

/* ---- The card ---- */

/* Adds a press to the timing strip. The oldest one goes when it is full. */
static void add_hit(music_tab* tab, double seconds) {
    uint32_t index;
    if (tab->hit_count == MUSIC_TAB_HITS) {
        memmove(&tab->hits[0], &tab->hits[1], (MUSIC_TAB_HITS - 1) * sizeof(tab->hits[0]));
        --tab->hit_count;
    }
    tab->hits[tab->hit_count].place = 50.0 + 50.0 * clamp(seconds / STRIP_SECONDS, -1.0, 1.0);
    ++tab->hit_count;
    for (index = 0; index < tab->hit_count; ++index) {
        tab->hits[index].last = index + 1 == tab->hit_count;
    }
}

/* The game judges the press with the time of its input event, and not with the
 * time at which it reads the event. */
static void play_card(music_tab* tab, uint64_t time) {
    const rkau_music_beat beat = read_beat(tab, time);
    const double seconds = beat.seconds_from_beat;
    rkau_event_id answer = tab->card_miss;
    check(tab, rkau_event_play(tab->audio, tab->card_play, NULL), "play the card");
    if (beat.is_playing == 0) {
        set_text(tab->verdict, sizeof(tab->verdict), "No music");
        tab->timing_text[0] = '\0';
        tab->on_beat = false;
        tab->combo = 0;
        return;
    }
    tab->on_beat = fabs(seconds) <= GOOD_SECONDS;
    if (fabs(seconds) <= PERFECT_SECONDS) {
        set_text(tab->verdict, sizeof(tab->verdict), "Perfect!");
        answer = tab->card_perfect;
    } else if (tab->on_beat) {
        set_text(tab->verdict, sizeof(tab->verdict), "Good");
        answer = tab->card_good;
    } else {
        set_text(tab->verdict, sizeof(tab->verdict), seconds < 0.0 ? "Too early" : "Too late");
    }
    tab->combo = tab->on_beat ? tab->combo + 1 : 0;
    snprintf(tab->timing_text, sizeof(tab->timing_text), "%ld ms %s",
             lround(fabs(seconds) * 1000.0), seconds < 0.0 ? "early" : "late");
    add_hit(tab, seconds);
    /* The notes of a good press wait for the next quarter beat (start_at in
     * events.toml), so they fit the music. */
    check(tab, rkau_event_play(tab->audio, answer, NULL), "play the answer of the card");
}

/* ---- The calibration ---- */

static int compare_seconds(const void* first, const void* second) {
    const double left = *(const double*)first;
    const double right = *(const double*)second;
    return (left > right) - (left < right);
}

/* The middle one of the presses is how late the player hears the beat: one bad
 * press does not change it. */
static void tap(music_tab* tab, uint64_t time) {
    const rkau_music_beat beat = read_beat(tab, time);
    if (tab->calibrated || beat.is_playing == 0 ||
        section_index(tab, beat.section) < MUSIC_SECTIONS) {
        return;
    }
    tab->taps[tab->tap_count] = beat.seconds_from_beat;
    tab->tap_done[tab->tap_count] = true;
    ++tab->tap_count;
    if (tab->tap_count == MUSIC_TAB_TAPS) {
        qsort(tab->taps, MUSIC_TAB_TAPS, sizeof(tab->taps[0]), compare_seconds);
        /* The presses are later than the delay that the context uses now. */
        tab->correction = delay_with(tab, delay_with(tab, tab->correction) - tab->device_delay +
                                              tab->taps[MUSIC_TAB_TAPS / 2]) -
                          tab->device_delay;
        apply_delay(tab);
        tab->calibrated = true;
    }
}

void music_tab_open_calibration(music_tab* tab) {
    if (tab->calibrating) {
        return;
    }
    tab->calibrating = true;
    tab->intensity_after = tab->intensity;
    clear_taps(tab);
    tab->section_after = tab->wanted_section;
    check(tab, rkau_music_play(tab->audio, tab->metronome, 0), "play the metronome");
}

void music_tab_close_calibration(music_tab* tab) {
    if (!tab->calibrating) {
        return;
    }
    tab->calibrating = false;
    tab->intensity = tab->intensity_after;
    /* The music from before starts at once under the end of the metronome, and
     * not at its next bar line. */
    check(tab, rkau_music_stop(tab->audio, CALIBRATION_FADE_SECONDS), "stop the metronome");
    if (tab->section_after != 0) {
        play_section(tab, tab->section_after);
    }
}

void music_tab_reset_correction(music_tab* tab) {
    tab->correction = 0.0;
    clear_taps(tab);
    apply_delay(tab);
}

void music_tab_set_device_delay(music_tab* tab, float seconds) {
    if ((double)seconds != tab->device_delay) {
        tab->device_delay = (double)seconds;
        clear_taps(tab);
        apply_delay(tab);
    }
}

void music_tab_press(music_tab* tab, uint64_t time) {
    if (tab->calibrating) {
        tap(tab, time);
    } else {
        play_card(tab, time);
    }
}

/* ---- The lights and the texts ---- */

static void light_lamps(music_tab* tab, const rkau_music_beat* beat) {
    uint32_t index;
    /* The light is full on the beat, and goes down until the next one. */
    const double left = 1.0 - (double)beat->beat_fraction;
    const double strength = left * left;
    tab->lamp_count = beat->beats_per_bar;
    if (tab->lamp_count == 0) {
        tab->lamp_count = DEFAULT_BEATS;
    } else if (tab->lamp_count > MUSIC_TAB_LAMPS) {
        tab->lamp_count = MUSIC_TAB_LAMPS;
    }
    for (index = 0; index < tab->lamp_count; ++index) {
        music_lamp* lamp = &tab->lamps[index];
        lamp->number = (int32_t)index + 1;
        lamp->lit = beat->is_playing != 0 && beat->beat == index + 1;
        lamp->size = LAMP_SIZE + (lamp->lit ? LAMP_GROWTH * strength : 0.0);
        lamp->glow = lamp->lit ? LAMP_GLOW * strength : 0.0;
    }
}

void music_tab_read_beat(music_tab* tab, uint64_t now) {
    const rkau_music_beat beat = read_beat(tab, now);
    const int heard = section_index(tab, beat.section);
    const int next = section_index(tab, beat.next_section);
    light_lamps(tab, &beat);
    /* The calm music follows the victory with no play of the player. A newer
     * play or stop counts more: the player still hears the victory for the
     * output delay after it. */
    if (heard == MUSIC_VICTORY && next == MUSIC_CALM && tab->wanted_section == beat.section) {
        tab->wanted_section = beat.next_section;
    }
    set_text(tab->section, sizeof(tab->section),
             heard < MUSIC_SECTIONS ? section_names[heard].name : "");
    set_text(tab->next_section, sizeof(tab->next_section),
             next < MUSIC_SECTIONS ? section_names[next].name : "");
    if (heard < MUSIC_SECTIONS) {
        snprintf(tab->place_text, sizeof(tab->place_text), "%s, bar %u, %.0f BPM",
                 section_names[heard].title, (unsigned)beat.bar, beat.bpm);
    } else {
        set_text(tab->place_text, sizeof(tab->place_text), "Press Calm, Battle or Victory");
    }
    if (heard < MUSIC_SECTIONS && next < MUSIC_SECTIONS) {
        /* The calm music that follows the victory waits for its end. */
        snprintf(tab->next_text, sizeof(tab->next_text), "Next: %s, at the %s",
                 section_names[next].title,
                 beat.next_section == tab->played_section ? "bar line" : "end");
    } else {
        tab->next_text[0] = '\0';
    }
}
