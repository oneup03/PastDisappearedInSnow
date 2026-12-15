#pragma once
#include <stdbool.h>

#include "audio_reader.h"

/* Takes the original player's sounds off a track that plays only once, or that the passes can't
 * clean on their own. See src/loop_clean.c. */

enum { CLEAN_PITCHES = 6, CLEAN_MOST_LAGS = 16, CLEAN_STEPS = 96 };

/* One of the player's sounds, from data/cues/sounds.toml: how long it's heard, in seconds, and its
 * strongest pitches with each one's level under the strongest. */
typedef struct CleanSound {
    char name[8];
    double core;
    bool typing;
    int count;
    float hz[CLEAN_PITCHES];
    float db[CLEAN_PITCHES];
} CleanSound;

/* The whole of a short sound, for taking a hit of it off: how long it rings, in seconds, and every
 * 125 Hz step it reaches, with each one's level under the strongest. */
typedef struct CleanWide {
    char name[8];
    double ring;
    int count;
    float hz[CLEAN_STEPS];
    float db[CLEAN_STEPS];
} CleanWide;

/* A longer sound the game asks for in a scripted stretch, as the pitches it holds: when each starts
 * and ends, in seconds from the sound's start, its Hz, and its level under the sound's loudest. */
typedef struct CleanTrack {
    float from, to, hz, db;
} CleanTrack;

typedef struct CleanTracked {
    char name[8];
    CleanTrack *tracks;
    int count;
} CleanTracked;

typedef struct CleanSounds {
    CleanSound *sounds;  /* for the filter, in the order they're listed */
    int count;
    CleanSound *longs;   /* longer than the filter's window: the alarm */
    int long_count;
    CleanWide *wides;
    int wide_count;
    CleanTracked *tracked;
    int tracked_count;
} CleanSounds;

/* A sound the recording is known to have, from a trace of the game lined up with it: the middle of
 * a short sound, or the start of a tracked one, in seconds from the start of what's cleaned. */
typedef struct CleanCue {
    double at;
    char name[8];
} CleanCue;

typedef struct CleanPlan {
    bool runs;                          /* runs of typing: safe on any track, so every render gets it */
    bool runs_lower;                    /* at the lower bar: for music, where it still finds nothing false */
    bool runs_seeded;                   /* with it, where there are voices: only runs with a hit at the first bar */
    const double *own;                  /* seconds in: moments that pass for typing but are the broadcast's own */
    int own_count;
    double piece_from, piece_round;     /* set a piece at a time: where it starts, and the loop's length or 0 */
    bool filter;                        /* the one-take filter */
    bool long_sounds;                   /* the long sounds, like the alarm: with the filter or alone */
    double copies[CLEAN_MOST_LAGS];     /* seconds to where the same music plays again exactly */
    bool copy_bass[CLEAN_MOST_LAGS];    /* where it holds is judged on the bass, which typing hardly reaches */
    int copy_count;
    double bars[CLEAN_MOST_LAGS];       /* seconds to where its bars come round: alike, not the same */
    int bar_count;
    const CleanCue *cues;               /* sounds known to be there: they come off whatever the stages find */
    int cue_count;
    const CleanSounds *sounds;
} CleanPlan;

/* Whether the runs stage takes this sound off: a text sound, or one as short (the cursor's blips). */
bool CleanTakesOffInRuns(const CleanSound *sound);

/* The whole of a short sound by name, or a longer one's tracks; NULL if the set has none. */
const CleanWide *CleanWideOf(const CleanSounds *set, const char *name);
const CleanTracked *CleanTrackedOf(const CleanSounds *set, const char *name);

/* Where the track repeats within its own recording: pitch by pitch, a moment that stands clearly
 * above its copy reads the copy, and one that briefly stands over its bars comes down to them.
 * `audio` is the loop, interleaved, from `source` seconds into `from`. False if it gave up. */
bool CleanCopies(const CleanPlan *plan, float *audio, long samples, int rate, const Recording *from, double source,
                 const float *gain, bool (*stopping)(void));

/* Runs of typing alone, round the loop: before CleanCopies, which otherwise patches a hit from a
 * copy that has typing of its own, and leaves pieces of both that no longer look like a hit. */
bool CleanRuns(const CleanPlan *plan, float *audio, long samples, int rate, bool (*stopping)(void));

/* Runs of typing, the filter and then the long sounds, all the way round the loop. False if it gave up. */
bool CleanFilter(const CleanPlan *plan, float *audio, long samples, int rate, bool (*stopping)(void));

/* The same over a stretch that plays once, from end to end. Nothing goes round, so the stretch
 * should have a second or two of the recording either side of what's kept. */
bool CleanStretch(const CleanPlan *plan, float *audio, long samples, int rate, bool (*stopping)(void));
