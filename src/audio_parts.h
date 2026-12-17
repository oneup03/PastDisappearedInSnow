#pragma once
#include <stdbool.h>

#include "audio_reader.h"
#include "desktop/sdl_compat.h"
#include "loop_render.h"
#include "session.h"
#include "types.h"

/* What the files behind audio.h share: what the cue files say of each part, and where its sound
 * comes from. audio.c decides what plays and sends it out. audio_cues.c reads data/cues.
 * audio_files.c gets the sound: the player's recordings, and the clean renders made from them. The
 * 3DS version has its own in place of that, as everything is rendered before it gets there. */

enum {
    CHANNELS = READER_CHANNELS,
    MAX_MAP_SEGMENTS = 16,
    MAX_LOOPS = 32,
    MAX_KEPT = 128,
    MAX_FILTERED = 256,
};

/* Part of the broadcast clock: clock = rate * media + offset, from this clock time on. */
typedef struct MapSegment {
    double clock_from, rate, offset;
} MapSegment;

/* Where to read a stretch of a loop's phase from: the start of the repeat that's cleanest
 * there, which may be anywhere in the recording, or in another part's. */
typedef struct Take {
    double phase, length, source;
    int part;       /* -1 for this part's own recording */
    float gain[CHANNELS];  /* to match this part's level: a track was mixed differently in places */
} Take;

/* A stretch of the recording where the same music repeats. Times are recording seconds. */
typedef struct Loop {
    double start, end, period;
    Take *takes;
    int take_count;
    RenderPass *passes;  /* every pass of this track, for the background render */
    int pass_count;
    void *rendered;      /* its clean pass once that's ready, set atomically */
    double fade;         /* a track that never truly repeats: seconds to cross into its start */
    RenderPatch *patches;  /* the player's sounds on it, for the background render */
    int patch_count;
    float tone[PART_COUNT][TONE_BANDS];  /* another recording's tone against this part's */
    bool has_tone[PART_COUNT];
    RenderRange *as_is;    /* stretches the background render leaves exactly as the takes are */
    double opening_ends;   /* where the dialogue its scene opens with is over */
    double closing_starts; /* and where the next long stretch of it starts */
    int as_is_count;
    CleanPlan clean;       /* cleaning its one take: see src/loop_clean.c */
    RenderBorrow *borrows; /* stretches its render takes from where the music comes round again */
    int borrow_count;
    bool suite;            /* the opening suite, rebuilt from sections in another order */
    bool leave_runs;       /* "runs = off": runs of typing aren't looked for in this one */
    double *own;           /* "own =": moments in it that pass for typing but are the broadcast's own */
    int own_count;
    CleanCue *left;        /* "left =": a sound still in its render at a known moment, in seconds in */
    int left_count;
} Loop;

/* A stretch inside a loop to leave as recorded: a voice or a cue over the music. */
typedef struct Kept {
    double from, to;
} Kept;

/* Part of a stretch of music in the player's turn, where the recording plays as it is: what plays
 * once it's rendered with the original player's sounds taken off. Times are recording seconds. */
typedef struct Filtered {
    double from, to;
    bool opens, closes;   /* the first and last piece of their stretch, which cross from the recording */
    bool scripted;        /* a scripted stretch: only the sounds the game then makes itself come off */
    long first, samples;  /* the same, in samples, once the recording's rate is known */
    SDL_AtomicInt ready;  /* FILTERED_RENDERED, or FILTERED_AS_IT_IS */
} Filtered;

enum {
    FILTERED_RENDERED = 1,  /* its render is on disk */
    FILTERED_AS_IT_IS = 2,  /* the cleaning found nothing there: the recording plays */
};

typedef struct AudioPart {
    bool loaded, missing;
    Recording recording;
    MapSegment map[MAX_MAP_SEGMENTS];
    int map_count;
    Loop loops[MAX_LOOPS];
    int loop_count;
    Kept kept[MAX_KEPT];
    int kept_count;
    Filtered filtered[MAX_FILTERED];  /* in the cue file's order: time order, then any written by hand */
    int filtered_count;
    Kept music[MAX_KEPT];  /* scripted stretches with only a loop's own music and the game's sounds on them */
    int music_count;
    double stop_at;   /* from here on the recording has nothing the game should play */
    double live_from; /* from here on it has none of the game's own sounds in it */
    CleanCue *cues;   /* "typed =" and "sounded =": sounds at known moments, in recording seconds: the game's own in
                       * scripted stretches, and by hand any of the recorded player's the stages can't find */
    int cue_count;
    double frame_period;   /* "frame period =": this recording's seconds to a frame of the game */
} AudioPart;
extern const char *const kPartKeys[PART_COUNT];  /* "zen", "chu", "kou" */
extern AudioPart g_parts[PART_COUNT];
extern CleanSounds g_sounds[PART_COUNT];  /* the player's sounds, for cleaning one take */

/* ---- audio_cues.c */

/* Fills in everything but the recording. */
bool CuesRead(int part, AudioPart *p);

/* ---- audio_files.c */

/* A part's cues and recording, the first time it's asked for. False if there's no recording. */
bool PartLoad(int part);

/* Once a part is playing: start on whatever renders are missing, this part's first. */
void PartsPrepare(int part);

/* Loads every part and has all its renders made before it returns. */
void PartsFinish(void);

/* The recording itself: go to a time in it, then take up to `most` samples at a time, in a buffer
 * the caller may change. 0 at its end, or if they aren't here yet, when asking again is right. */
void RecordingSeek(const AudioPart *from, int rate, double media);
int RecordingTake(int16 **pcm, int most);
void RecordingForget(void);  /* reading then needs a seek first */

/* Whether a loop's clean pass is there to play, and up to `*count` samples of it from `at`: with
 * fewer, *count says how many. NULL if they aren't here yet. */
bool LoopReady(const Loop *loop);
const int16 *LoopTake(const Loop *loop, long at, int *count);

/* `count` samples of a filtered stretch's render, from `at` samples in. */
bool FilteredTake(const AudioPart *p, const Filtered *f, long at, int16 *out, int count);

void FilesClose(void);
