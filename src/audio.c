/* The broadcast's radio audio.
 *
 * The original stream ran alongside the game and took no notice of what the player did,
 * so a recording is simply a timeline: each part has straight lines from the broadcast
 * clock to places in its recording (data/cues). Every frame, the player asks where the
 * clock says the audio should be and steers towards it, so pausing, fast-forward, save
 * states and rewind all land in the right place with no state of their own.
 *
 * The investigation music repeats exactly, and the person who recorded it was playing
 * along, so the recording has their sound effects in it. Each repeat has them in different
 * places, so for each slice of a loop the cue file names the repeat that's cleanest there.
 * Playback works in "logical" recording time, which maps to whichever repeat is the clean
 * one. When unlimited mode stops the clock, logical time just goes round the loop.
 *
 * A background thread then makes each loop cleaner still (src/loop_render.c) and keeps the
 * result beside the recordings. Once a loop's is ready, it's what plays. Until then, or if
 * a recording it needs is missing, the takes do.
 *
 * Elsewhere the recording plays as it is, which is right wherever its sounds are the game's own.
 * In the player's turn the game plays their sounds itself, so the cue file names the stretches
 * of music there (`filter =`), and the same thread takes the original player's sounds off them
 * (src/loop_clean.c). Those are long, so they stay on disk and play from there.
 */
#include "audio.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#define TraceTruncate(f, at) _chsize(_fileno(f), (long)(at))
#else
#include <unistd.h>
#define TraceTruncate(f, at) ftruncate(fileno(f), (off_t)(at))
#endif

#include "audio_reader.h"
#include "bsx_wram.h"
#include "common_rtl.h"
#include "desktop/sdl_compat.h"
#include "host_paths.h"
#include "loop_render.h"
#include "numbers.h"
#include "pacing.h"
#include "script.h"
#include "session.h"
#include "soundtrack.h"

enum {
    CHANNELS = READER_CHANNELS,
    FRAMES_PER_MINUTE = 3606,
    RENDER_VERSION = 10,
    MAX_PASS_SEGMENTS = 256,
    MAX_PATCH_LINES = 8,
    PATCH_GROW = 256,
    RENDERED_BLOCK_SAMPLES = 2048,
    MAX_MAP_SEGMENTS = 16,
    MAX_LOOPS = 32,
    MAX_KEPT = 128,
    MAX_FILTERED = 256,
    CLOCK_MINUTE_ROLLED = 0x40,
    BROADCAST_HOUR = 18,
};

static const char *const kPartKeys[PART_COUNT] = {"zen", "chu", "kou"};
static const double kQueueSeconds = 0.20;
static const double kWrappedSeconds = 1800.0;  /* a scene this far after the clock: it wrapped */
static const int kSteadyFrames = 15;           /* a quarter of a second */
/* Playback follows the clock by playing a little faster or slower: from kNudgeSeconds out, by
 * kNudgeRatio and more the further out it is, up to kNudgeMost. That rides out a machine running a
 * per cent or two slow, or a stall of a few tenths of a second, which used to dip through silence
 * once it passed a quarter of a second. Past kResyncSeconds it does jump. */
static const double kResyncSeconds = 0.5;
static const double kNudgeSeconds = 0.03;
static const float kNudgeRatio = 0.005f, kNudgeMore = 0.06f, kNudgeMost = 0.02f;
static const double kFramesPerSecond = 60.0988;
static const float kFadeStep = 1.0f / 15.0f;
static const double kFilteredPiece = 30.0;   /* seconds at most in each render, so the first is soon ready */
static const double kFilteredMargin = 2.0;   /* of the recording either side, for the filter to judge by */
static const double kFilteredEdge = 0.02;    /* to cross from the recording as it is, and back */
static const double kRecheckSeconds = 1.0;   /* while a filtered stretch is still being rendered */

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
    double stop_at;   /* from here on the recording has nothing the game should play */
    double live_from; /* from here on it has none of the game's own sounds in it */
    CleanCue *cues;   /* "typed =" and "sounded =": sounds at known moments, in recording seconds: the game's own in
                       * scripted stretches, and by hand any of the recorded player's the stages can't find */
    int cue_count;
    double frame_period;   /* "frame period =": this recording's seconds to a frame of the game */
} AudioPart;

static AudioPart g_parts[PART_COUNT];
static CleanSounds g_sounds[PART_COUNT];  /* the player's sounds, for cleaning one take */

static bool Cleans(const Loop *loop) {
    return loop->clean.runs || loop->clean.filter || loop->clean.long_sounds || loop->clean.copy_count || loop->clean.bar_count;
}

/* Cleaning that stands in for a second take, so the first time through can play it too. */
static bool CleansTheTake(const Loop *loop) { return loop->clean.filter || loop->clean.copy_count || loop->clean.bar_count; }
static char g_audio_dir[1024] = "audio";
static SDL_AudioStream *g_stream;
static int g_stream_rate;
static int g_current_part = -1;
static Reader g_reader;
static double g_logical;      /* the recording time of the next sample to decode */
static bool g_positioned;     /* false: must start from where the clock says */
static bool g_scripted;            /* not the player's turn: the recording plays as it is */
static const Loop *g_scene_loop;   /* the player's turn: the scene's music where no loop is playing */
static bool g_dip_pending;         /* the music changes: dip through silence to the new one */
static long g_block_samples;  /* left to play before the next look at the cue data */
static float g_read_gain[CHANNELS] = {1.0f, 1.0f};
static const int16 *g_rendered;  /* when a loop's clean pass is what's playing */
static long g_rendered_at, g_rendered_length;
static Filtered *g_filtered;     /* or a filtered stretch, read from its file */
static long g_filtered_at;
static FILE *g_filtered_file;
static const Filtered *g_filtered_open;  /* which one that file is */
static long g_filtered_position;         /* and where in it the next read is */
static int g_first_to_render;
static float g_gain = 1.0f;
static float g_soundtrack;   /* how far a soundtrack version has faded in over this */
static SDL_Thread *g_render_thread;
static SDL_AtomicInt g_render_stop;
static bool g_use_recording = true;

void AudioSetDirectory(const char *audio_dir) { snprintf(g_audio_dir, sizeof(g_audio_dir), "%s", audio_dir); }

static int PartOfKey(const char *key) {
    for (int i = 0; i < PART_COUNT; i++) {
        if (strcmp(key, kPartKeys[i]) == 0)
            return i;
    }
    return -1;
}

/* "patch = <from> <to>" and then the lines above the low band, in Hz. */
static void ReadPatch(Loop *loop, const char *text) {
    double range[2];
    const char *at = After(text, "patch = ");
    if (!at || ReadNumbers(at, range, 2, &at) != 2)
        return;
    float *lines = (float *)malloc(sizeof(float) * MAX_PATCH_LINES);
    int count = ReadFloats(at, lines, MAX_PATCH_LINES, NULL);
    if (loop->patch_count % PATCH_GROW == 0)
        loop->patches = (RenderPatch *)realloc(loop->patches, sizeof(RenderPatch) * (size_t)(loop->patch_count + PATCH_GROW));
    loop->patches[loop->patch_count++] = (RenderPatch){range[0], range[1], lines, count};
}

/* "copies = <lag> ...", "bass copies = <lag> ..." or "bars = <lag> ...": where the music comes round again,
 * in seconds. */
static void ReadLags(const char *text, double *lags, int *count) {
    const char *at = strchr(text, '=');
    *count += ReadNumbers(at ? at + 1 : text, lags + *count, CLEAN_MOST_LAGS - *count, NULL);
}

/* data/cues/sounds.toml: "<kind> = <part> <name> <seconds heard> <hz>[:<db>] ...", where the
 * kind is sound, typing or long; and "pitches" and "track" lines, the whole of a sound. */
static void ReadSounds(void) {
    static bool read;
    if (read)
        return;
    read = true;
    char path[1200], line[1024];
    if (!snesrecomp_exe_dir_path("data/cues/sounds.toml", path, sizeof(path)))
        snprintf(path, sizeof(path), "data/cues/sounds.toml");
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "[audio] no %s: one-take tracks stay as recorded\n", path);
        return;
    }
    while (fgets(line, sizeof(line), f)) {
        char kind[8], key[8];
        CleanSound sound = {0};
        int used = 0;
        const char *at;
        if (sscanf(line, "%7s = %7s %7s%n", kind, key, sound.name, &used) != 3 ||
            ReadNumbers(line + used, &sound.core, 1, &at) != 1)
            continue;
        int part = PartOfKey(key);
        if (part >= 0 && strcmp(kind, "pitches") == 0) {
            /* "pitches = <part> <name> <seconds it rings> <hz>:<db> ..." */
            CleanSounds *set = &g_sounds[part];
            CleanWide *grown = (CleanWide *)realloc(set->wides, sizeof(CleanWide) * (size_t)(set->wide_count + 1));
            if (!grown)
                break;
            set->wides = grown;
            CleanWide *wide = &grown[set->wide_count++];
            memset(wide, 0, sizeof(*wide));
            snprintf(wide->name, sizeof(wide->name), "%s", sound.name);
            wide->ring = sound.core;
            float hz, db;
            while (wide->count < CLEAN_STEPS && ReadFloats(at, &hz, 1, &at) == 1) {
                db = 0;
                if (*at == ':')
                    ReadFloats(at + 1, &db, 1, &at);
                wide->hz[wide->count] = hz;
                wide->db[wide->count++] = db;
            }
            continue;
        }
        if (part >= 0 && strcmp(kind, "track") == 0) {
            /* "track = <part> <name> <from> <to> <hz> <db>" */
            float rest[3];
            if (ReadFloats(at, rest, 3, NULL) != 3)
                continue;
            CleanSounds *set = &g_sounds[part];
            CleanTracked *tracked = (CleanTracked *)CleanTrackedOf(set, sound.name);
            if (!tracked) {
                CleanTracked *grown = (CleanTracked *)realloc(set->tracked, sizeof(CleanTracked) * (size_t)(set->tracked_count + 1));
                if (!grown)
                    break;
                set->tracked = grown;
                tracked = &grown[set->tracked_count++];
                memset(tracked, 0, sizeof(*tracked));
                snprintf(tracked->name, sizeof(tracked->name), "%s", sound.name);
            }
            CleanTrack *more = (CleanTrack *)realloc(tracked->tracks, sizeof(CleanTrack) * (size_t)(tracked->count + 1));
            if (!more)
                break;
            tracked->tracks = more;
            more[tracked->count++] = (CleanTrack){(float)sound.core, rest[0], rest[1], rest[2]};
            continue;
        }
        bool is_long = strcmp(kind, "long") == 0;
        if (part < 0 || (!is_long && strcmp(kind, "sound") != 0 && strcmp(kind, "typing") != 0))
            continue;
        sound.typing = strcmp(kind, "typing") == 0;
        float hz, db;
        while (sound.count < CLEAN_PITCHES && ReadFloats(at, &hz, 1, &at) == 1) {
            db = 0;
            if (*at == ':')
                ReadFloats(at + 1, &db, 1, &at);
            sound.hz[sound.count] = hz;
            sound.db[sound.count++] = db;
        }
        CleanSounds *set = &g_sounds[part];
        CleanSound **list = is_long ? &set->longs : &set->sounds;
        int *count = is_long ? &set->long_count : &set->count;
        CleanSound *grown = (CleanSound *)realloc(*list, sizeof(CleanSound) * (size_t)(*count + 1));
        if (!grown)
            break;
        grown[(*count)++] = sound;
        *list = grown;
    }
    fclose(f);
}

/* "tone = <part>" and a gain in dB for each band: see TONE_BANDS. */
static void ReadTone(Loop *loop, const char *text) {
    char key[8];
    int used = 0;
    if (sscanf(text, "tone = %3s%n", key, &used) != 1)
        return;
    int part = PartOfKey(key);
    if (part < 0)
        return;
    float values[TONE_BANDS];
    if (ReadFloats(text + used, values, TONE_BANDS, NULL) != TONE_BANDS)
        return;
    memcpy(loop->tone[part], values, sizeof(values));
    loop->has_tone[part] = true;
}

/* "pass = <part> <left gain> <right gain>" and then <phase> <offset> pairs. */
static void ReadPass(Loop *loop, const char *text) {
    char key[8];
    float gain[2];
    int used = 0;
    const char *at;
    if (sscanf(text, "pass = %3s%n", key, &used) != 1 || ReadFloats(text + used, gain, 2, &at) != 2)
        return;
    int part = PartOfKey(key);
    if (part < 0)
        return;
    RenderSegment *segments = (RenderSegment *)malloc(sizeof(RenderSegment) * MAX_PASS_SEGMENTS);
    int count = 0;
    double pair[2];
    while (count < MAX_PASS_SEGMENTS && ReadNumbers(at, pair, 2, &at) == 2)
        segments[count++] = (RenderSegment){pair[0], pair[1]};
    loop->passes = (RenderPass *)realloc(loop->passes, sizeof(RenderPass) * (size_t)(loop->pass_count + 1));
    loop->passes[loop->pass_count++] = (RenderPass){&g_parts[part].recording, {gain[0], gain[1]}, segments, count};
}

/* "filter = <from> <to>" or "scripted = <from> <to>": in pieces of equal length, none longer than
 * kFilteredPiece. */
static void AddFiltered(AudioPart *p, double from, double to, bool scripted) {
    int pieces = (int)ceil((to - from) / kFilteredPiece - 1e-9);
    for (int i = 0; i < pieces && p->filtered_count < MAX_FILTERED; i++) {
        Filtered *f = &p->filtered[p->filtered_count++];
        f->scripted = scripted;
        f->from = from + (to - from) * i / pieces;
        f->to = i + 1 == pieces ? to : from + (to - from) * (i + 1) / pieces;
        f->opens = i == 0;
        f->closes = i + 1 == pieces;
    }
}

static void AddCue(AudioPart *p, const char *name, double at) {
    if (p->cue_count % 256 == 0) {
        CleanCue *grown = (CleanCue *)realloc(p->cues, sizeof(CleanCue) * (size_t)(p->cue_count + 256));
        if (!grown)
            return;
        p->cues = grown;
    }
    CleanCue *cue = &p->cues[p->cue_count++];
    cue->at = at;
    snprintf(cue->name, sizeof(cue->name), "%s", name);
}

/* "typed = <sound> <first> <frames a slot> <slots>": a run of text, one character's time a slot,
 * where 1 is a character that sounds, from the middle of the first. "sounded = <sound> <at>": one
 * sound, a short one by its middle and a tracked one by its start. Both in recording seconds. */
static void ReadTyped(AudioPart *p, const char *text) {
    char name[8], slots[4096];
    double first;
    int step;
    if (sscanf(text, "%7s %lf %d %4095s", name, &first, &step, slots) != 4 || p->frame_period <= 0)
        return;
    for (int i = 0; slots[i]; i++) {
        if (slots[i] == '1')
            AddCue(p, name, first + i * step * p->frame_period);
    }
}

static bool ReadCues(int part, AudioPart *p) {
    char leaf[64], path[1200], line[8192];
    snprintf(leaf, sizeof(leaf), "data/cues/%s.toml", kPartKeys[part]);
    if (!snesrecomp_exe_dir_path(leaf, path, sizeof(path)))
        snprintf(path, sizeof(path), "%s", leaf);
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "[audio] no %s\n", path);
        return false;
    }
    double rate = 0, offset = 0;
    while (fgets(line, sizeof(line), f)) {
        double n[3];
        const char *at;
        Loop *loop = p->loop_count ? &p->loops[p->loop_count - 1] : NULL;
        if ((at = After(line, "rate = ")) && ReadNumbers(at, n, 1, NULL) == 1) {
            rate = n[0];
        } else if ((at = After(line, "offset = ")) && ReadNumbers(at, n, 1, NULL) == 1) {
            offset = n[0];
        } else if ((at = After(line, "stop = ")) && ReadNumbers(at, n, 1, NULL) == 1) {
            p->stop_at = n[0];
        } else if ((at = After(line, "live = ")) && ReadNumbers(at, n, 1, NULL) == 1) {
            p->live_from = n[0];
        } else if ((at = After(line, "map = ")) && ReadNumbers(at, n, 3, NULL) == 3 && p->map_count < MAX_MAP_SEGMENTS) {
            p->map[p->map_count++] = (MapSegment){n[0], n[1], n[2]};
        } else if ((at = After(line, "loop = ")) && ReadNumbers(at, n, 3, NULL) == 3 && p->loop_count < MAX_LOOPS) {
            p->loops[p->loop_count++] = (Loop){.start = n[0], .end = n[1], .period = n[2]};
        } else if ((at = After(line, "fade = ")) && ReadNumbers(at, n, 1, NULL) == 1 && loop) {
            loop->fade = n[0];
        } else if (strncmp(line, "patch = ", 8) == 0 && loop) {
            ReadPatch(loop, line);
        } else if (strncmp(line, "pass = ", 7) == 0 && loop) {
            ReadPass(loop, line);
        } else if (strncmp(line, "tone = ", 7) == 0 && loop) {
            ReadTone(loop, line);
        } else if (strncmp(line, "clean = filter", 14) == 0 && loop) {
            loop->clean.filter = loop->clean.long_sounds = true;
        } else if (strncmp(line, "clean = long", 12) == 0 && loop) {
            loop->clean.long_sounds = true;
        } else if (strncmp(line, "runs = off", 10) == 0 && loop) {
            loop->leave_runs = true;
        } else if (strncmp(line, "own = ", 6) == 0 && loop) {
            /* "own = <seconds in> ...": moments that pass for typing but are the broadcast's own. */
            double more[64];
            int count = ReadNumbers(line + 6, more, 64, NULL);
            double *grown = (double *)realloc(loop->own, sizeof(double) * (size_t)(loop->own_count + count + 1));
            if (grown) {
                memcpy(grown + loop->own_count, more, sizeof(double) * (size_t)count);
                loop->own = grown;
                loop->own_count += count;
            }
        } else if ((at = After(line, "left = ")) && loop) {
            /* "left = <sound> <seconds in>": what the stages leave of a sound in this render, by its middle. */
            CleanCue cue;
            int used = 0;
            CleanCue *grown = (CleanCue *)realloc(loop->left, sizeof(CleanCue) * (size_t)(loop->left_count + 1));
            if (grown && sscanf(at, "%7s%n", cue.name, &used) == 1 && ReadNumbers(at + used, &cue.at, 1, NULL) == 1) {
                grown[loop->left_count++] = cue;
            }
            if (grown)
                loop->left = grown;
        } else if (strncmp(line, "copies = ", 9) == 0 && loop) {
            ReadLags(line, loop->clean.copies, &loop->clean.copy_count);
        } else if (strncmp(line, "bass copies = ", 14) == 0 && loop) {
            int from = loop->clean.copy_count;
            ReadLags(line, loop->clean.copies, &loop->clean.copy_count);
            for (int i = from; i < loop->clean.copy_count; i++)
                loop->clean.copy_bass[i] = true;
        } else if (strncmp(line, "bars = ", 7) == 0 && loop) {
            ReadLags(line, loop->clean.bars, &loop->clean.bar_count);
        } else if (strncmp(line, "suite = ", 8) == 0 && loop) {
            loop->suite = true;
        } else if ((at = After(line, "borrow = ")) && ReadNumbers(at, n, 3, NULL) == 3 && loop) {
            loop->borrows = (RenderBorrow *)realloc(loop->borrows, sizeof(RenderBorrow) * (size_t)(loop->borrow_count + 1));
            loop->borrows[loop->borrow_count++] = (RenderBorrow){n[0], n[1], n[2]};
        } else if ((at = After(line, "asis = ")) && ReadNumbers(at, n, 2, NULL) == 2 && loop) {
            loop->as_is = (RenderRange *)realloc(loop->as_is, sizeof(RenderRange) * (size_t)(loop->as_is_count + 1));
            loop->as_is[loop->as_is_count++] = (RenderRange){n[0], n[1]};
        } else if ((at = After(line, "take = ")) && ReadNumbers(at, n, 3, &at) == 3 && loop) {
            /* Then, optionally, the part it's from ("." for this one) and its gains. */
            char key[8] = "";
            float gain[2] = {1.0f, 1.0f};
            int used = 0;
            if (sscanf(at, "%3s%n", key, &used) == 1)
                ReadFloats(at + used, gain, 2, NULL);
            loop->takes = (Take *)realloc(loop->takes, sizeof(Take) * (size_t)(loop->take_count + 1));
            loop->takes[loop->take_count++] = (Take){n[0], n[1], n[2], PartOfKey(key), {gain[0], gain[1]}};
        } else if ((at = After(line, "keep = ")) && ReadNumbers(at, n, 2, NULL) == 2 && p->kept_count < MAX_KEPT) {
            p->kept[p->kept_count++] = (Kept){n[0], n[1]};
        } else if ((at = After(line, "filter = ")) && ReadNumbers(at, n, 2, NULL) == 2 && n[1] > n[0]) {
            AddFiltered(p, n[0], n[1], false);
        } else if ((at = After(line, "scripted = ")) && ReadNumbers(at, n, 2, NULL) == 2 && n[1] > n[0]) {
            AddFiltered(p, n[0], n[1], true);
        } else if ((at = After(line, "frame period = ")) && ReadNumbers(at, n, 1, NULL) == 1) {
            p->frame_period = n[0];
        } else if ((at = After(line, "typed = "))) {
            ReadTyped(p, at);
        } else if ((at = After(line, "sounded = "))) {
            char name[8];
            int used = 0;
            if (sscanf(at, "%7s%n", name, &used) == 1 && ReadNumbers(at + used, n, 1, NULL) == 1)
                AddCue(p, name, n[0]);
        }
    }
    fclose(f);
    ReadSounds();
    /* Runs of typing come off every render: that stage finds nothing in music or a voice. */
    for (int i = 0; i < p->loop_count; i++) {
        p->loops[i].clean.sounds = &g_sounds[part];
        p->loops[i].clean.runs = !p->loops[i].leave_runs;
        p->loops[i].clean.runs_lower = true;  /* a render is music: a voice over it is only ever on the first pass */
        p->loops[i].clean.own = p->loops[i].own;
        p->loops[i].clean.own_count = p->loops[i].own_count;
        p->loops[i].clean.cues = p->loops[i].left;
        p->loops[i].clean.cue_count = p->loops[i].left_count;
    }
    if (!p->map_count && rate > 0)
        p->map[p->map_count++] = (MapSegment){0, rate, offset};
    return p->map_count > 0;
}

/* A soundtrack version waits for the dialogue a scene opens with: lines kept as recorded that
 * run on, with no more than a short pause, from the loop's start. */
static double OpeningEnds(const AudioPart *p, const Loop *loop) {
    enum { MOST_PASSES = 64 };
    static const double kPause = 2.0, kAfter = 0.5;
    double at = loop->start;
    for (int pass = 0; pass < MOST_PASSES; pass++) {
        bool moved = false;
        for (int i = 0; i < p->kept_count; i++) {
            if (p->kept[i].from <= at + kPause && p->kept[i].to > at) {
                at = p->kept[i].to;
                moved = true;
            }
        }
        if (!moved)
            break;
    }
    return at == loop->start ? at : at + kAfter;
}

/* A soundtrack version gives way to the next real stretch of dialogue. Short lines go under it. */
static double ClosingStarts(const AudioPart *p, const Loop *loop) {
    static const double kLongLine = 4.0;
    double at = loop->end;
    for (int i = 0; i < p->kept_count; i++) {
        const Kept *k = &p->kept[i];
        if (k->from >= loop->opening_ends && k->from < at && k->to - k->from >= kLongLine)
            at = k->from;
    }
    return at;
}

static bool LoadPart(int part) {
    AudioPart *p = &g_parts[part];
    if (p->loaded || p->missing)
        return p->loaded;
    p->missing = true;
    char path[1200];
    snprintf(path, sizeof(path), "%s/%s.mp3", g_audio_dir, kPartKeys[part]);
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    fclose(f);
    if (!ReadCues(part, p) || !RecordingLoad(&p->recording, path))
        return false;
    for (int i = 0; i < p->loop_count; i++) {
        p->loops[i].opening_ends = OpeningEnds(p, &p->loops[i]);
        p->loops[i].closing_starts = ClosingStarts(p, &p->loops[i]);
    }
    for (int i = 0; i < p->filtered_count; i++) {
        Filtered *f = &p->filtered[i];
        f->first = lround(f->from * p->recording.sample_rate);
        f->samples = lround(f->to * p->recording.sample_rate) - f->first;
    }
    p->missing = false;
    p->loaded = true;
    fprintf(stderr, "[audio] %s: %d frames at %d Hz\n", kPartKeys[part], p->recording.frame_count, p->recording.sample_rate);
    return true;
}

static bool OpenStream(int rate) {
    if (g_stream && g_stream_rate == rate)
        return true;
    if (g_stream)
        SDL_DestroyAudioStream(g_stream);
    SDL_AudioSpec spec = {SDL_AUDIO_S16, CHANNELS, rate};
    g_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    g_stream_rate = rate;
    if (!g_stream) {
        fprintf(stderr, "[audio] no audio stream: %s\n", SDL_GetError());
        return false;
    }
    SDL_ResumeAudioStreamDevice(g_stream);
    return true;
}

static double ClockToMedia(const AudioPart *p, double clock) {
    const MapSegment *segment = &p->map[0];
    for (int i = 1; i < p->map_count; i++) {
        if (clock >= p->map[i].clock_from)
            segment = &p->map[i];
    }
    return (clock - segment->offset) / segment->rate;
}

static const Loop *LoopAt(const AudioPart *p, double media) {
    for (int i = 0; i < p->loop_count; i++) {
        if (media >= p->loops[i].start && media < p->loops[i].end)
            return &p->loops[i];
    }
    return NULL;
}

/* A track with only one take, once cleaned, plays its render the first time through as well:
 * there the render is the recording, cleaned, up to where its end starts to cross back into its
 * start. Until then, or -1 if not here. */
static double CleanedUntil(const AudioPart *p, double logical) {
    const Loop *loop = LoopAt(p, logical);
    if (!loop || !CleansTheTake(loop) || loop->take_count != 1 || loop->pass_count >= 2 ||
        !SDL_GetAtomicPointer((void **)&loop->rendered))
        return -1;
    const Take *take = &loop->takes[0];
    const double from = take->source - take->phase, until = from + loop->period - loop->fade;
    if (take->part >= 0 || fabs(remainder(from - loop->start, loop->period)) > 1e-6 || logical < from || logical >= until)
        return -1;
    return until;
}

/* The recording as it is from a logical time, or its filtered render where there's one ready.
 * Holds no longer than either lasts. A stretch still being rendered is looked at again soon. */
static double Recorded(const AudioPart *p, double logical, double *hold_for) {
    const int rate = p->recording.sample_rate;
    const long at = lround(logical * rate);
    /* In any order: one written by hand can follow the rest. */
    for (int i = 0; i < p->filtered_count; i++) {
        Filtered *f = (Filtered *)&p->filtered[i];
        if (at >= f->first + f->samples)
            continue;
        if (at < f->first) {
            if ((double)(f->first - at) / rate < *hold_for)
                *hold_for = (double)(f->first - at) / rate;
            continue;
        }
        double left = (double)(f->first + f->samples - at) / rate;
        const int ready = SDL_GetAtomicInt(&f->ready);
        if (ready == FILTERED_RENDERED) {
            g_filtered = f;
            g_filtered_at = at - f->first;
        } else if (!ready && kRecheckSeconds < left) {
            left = kRecheckSeconds;
        }
        if (left < *hold_for)
            *hold_for = left;
        break;
    }
    return logical;
}

/* Where to read for a logical time, and how long that holds before looking again. Takes
 * are cut at particular samples, so this has to land on them exactly. Holding keeps to the
 * music: a voice over one pass of it is only for the first time through. */
static double PhysicalMedia(const AudioPart *p, double logical, const Loop *holding, const AudioPart **from, double *hold_for) {
    enum { A_LONG_TIME = 3600 };
    const int rate = p->recording.sample_rate;
    const double half_sample = 0.5 / rate;
    *hold_for = A_LONG_TIME;
    *from = p;
    g_read_gain[0] = g_read_gain[1] = 1.0f;
    g_rendered = NULL;
    g_filtered = NULL;
    /* A scripted stretch plays the recording as broadcast, voices and the game's own sounds and
     * all: the original player could do nothing there. A turn change decides again. */
    if (g_scripted && !holding)
        return Recorded(p, logical, hold_for);
    const double cleaned_until = holding ? -1 : CleanedUntil(p, logical + half_sample);
    for (int i = 0; i < p->kept_count && !holding && cleaned_until < 0; i++) {
        if (logical + half_sample >= p->kept[i].from && logical + half_sample < p->kept[i].to) {
            *hold_for = p->kept[i].to - logical;
            return Recorded(p, logical, hold_for);
        }
    }
    /* A hold less than a period into its loop goes back to before the loop starts. In the
     * player's turn outside any loop, the scene's own music goes round at the phase it would have
     * at its start, so it carries on into the loop itself without a seam. */
    const Loop *loop = holding ? holding : LoopAt(p, logical);
    bool scene_music = false;
    if (!loop && g_scene_loop && g_scene_loop->take_count) {
        loop = g_scene_loop;
        scene_music = true;
    }
    if (!loop || !loop->take_count) {
        for (int i = 0; i < p->loop_count; i++) {
            if (p->loops[i].start > logical && p->loops[i].start - logical < *hold_for)
                *hold_for = p->loops[i].start - logical;
        }
        return Recorded(p, logical, hold_for);
    }
    double phase = fmod(logical - loop->start + half_sample, loop->period);
    phase = (phase < 0 ? phase + loop->period : phase) - half_sample;
    const Take *take = NULL;
    const int16 *rendered = (const int16 *)SDL_GetAtomicPointer((void **)&loop->rendered);
    if (rendered) {
        g_rendered = rendered;
        g_rendered_length = lround(loop->period * rate);
        g_rendered_at = lround(phase * rate);
        *hold_for = loop->period - phase;
        if (cleaned_until >= 0 && cleaned_until - logical < *hold_for)
            *hold_for = cleaned_until - logical;
    } else {
        take = &loop->takes[loop->take_count - 1];
        for (int i = 0; i < loop->take_count; i++) {
            if (phase + half_sample < loop->takes[i].phase + loop->takes[i].length) {
                take = &loop->takes[i];
                break;
            }
        }
        *hold_for = take->phase + take->length - phase;
    }
    if (scene_music && logical < loop->start && loop->start - logical < *hold_for)
        *hold_for = loop->start - logical;
    for (int i = 0; i < p->kept_count && !holding; i++) {
        if (p->kept[i].from > logical + half_sample && p->kept[i].from - logical < *hold_for)
            *hold_for = p->kept[i].from - logical;
    }
    if (!take)
        return logical;
    if (take->part >= 0) {
        /* Without that part's recording, this one's has to do. */
        if (!LoadPart(take->part))
            return logical;
        *from = &g_parts[take->part];
    }
    g_read_gain[0] = take->gain[0];
    g_read_gain[1] = take->gain[1];
    return take->source + phase;
}

static void TraceDrop(long queued, int rate);

/* Development aid: PVS_TRACE_STEADY=1 has the queue run down by the game's frames, not by the
 * sound card's clock, so PVS_TRACE_PCM is what a machine keeping perfect time would play, however
 * slowly or quickly this one runs (turbo included). Nothing is heard meanwhile. */
static bool g_steady;
static double g_steady_queued;  /* samples */
static float g_steady_ratio = 1.0f;  /* the speed playback was last asked for, which the sound card would follow */

static bool Steady(void) {
    static int checked;
    if (!checked) {
        checked = 1;
        g_steady = getenv("PVS_TRACE_STEADY") != NULL;
    }
    return g_steady;
}

static long QueuedBytes(void) {
    return Steady() ? lround(g_steady_queued) * (long)(CHANNELS * sizeof(int16)) : SDL_GetAudioStreamQueued(g_stream);
}

/* Where one source's audio stops and another's starts, the wave jumps: a click. What's queued last
 * is remembered, and the first few milliseconds of the new source are shifted to start from it,
 * the shift running out over kSpliceSeconds. */
static const double kSpliceSeconds = 0.008;
enum { SPLICE_MOST = 512 };
static int16 g_last_out[CHANNELS];
static bool g_have_last;     /* false after the queue is cleared: nothing to carry on from */
static const void *g_source; /* what the last block read from, and where it got to */
static double g_source_end;
static int g_splice_left, g_splice_length;
static float g_splice_step[CHANNELS];

static void ClearQueue(void) {
    SDL_ClearAudioStream(g_stream);
    g_steady_queued = 0;
    g_have_last = false;
    g_splice_left = 0;
}

/* Start playing from a logical time, dropping what's queued. */
static void Reposition(const AudioPart *p, double logical) {
    const int rate = p->recording.sample_rate;
    TraceDrop(QueuedBytes(), rate);
    ClearQueue();
    g_logical = round(logical * rate) / rate;
    g_block_samples = 0;
    g_positioned = true;
    g_dip_pending = false;
    g_rendered = NULL;
    g_filtered = NULL;
    ReaderReset(&g_reader);
}

static double QueuedSeconds(const AudioPart *p) {
    return QueuedBytes() / (double)(CHANNELS * sizeof(int16) * (size_t)p->recording.sample_rate);
}

/* Where the audio that's playing right now has reached. */
static double PlayingMedia(const AudioPart *p) { return g_logical - QueuedSeconds(p); }

/* A render on disk starts with this. */
typedef struct RenderedHeader {
    char magic[4];
    uint32 key, samples, rate;
} RenderedHeader;

/* Development aid: PVS_TRACE_PCM=<file> keeps a copy of what's heard, near enough: everything sent
 * to the stream, less what a reposition drops, faded either side of it as the gain is. */
static FILE *g_trace_pcm;
static long g_trace_fade_in, g_trace_fade_length;

static FILE *TracePcmFile(void) {
    static int checked;
    if (!checked) {
        checked = 1;
        const char *path = getenv("PVS_TRACE_PCM");
        g_trace_pcm = path ? fopen(path, "wb+") : NULL;
    }
    return g_trace_pcm;
}

static float TraceRamp(long step, long steps) { return steps > 0 ? (float)step / (float)steps : 1.0f; }

static void TracePcm(const int16 *pcm, int samples) {
    FILE *f = TracePcmFile();
    if (!f)
        return;
    int16 faded[2 * 1024];
    for (int done = 0; done < samples;) {
        int count = samples - done < 1024 ? samples - done : 1024;
        const int16 *from = pcm + done * CHANNELS;
        if (g_trace_fade_in > 0) {
            for (int i = 0; i < count; i++) {
                long left = g_trace_fade_in - i;
                float g = left > 0 ? TraceRamp(g_trace_fade_length - left, g_trace_fade_length) : 1.0f;
                for (int c = 0; c < CHANNELS; c++)
                    faded[i * CHANNELS + c] = (int16)lrintf(from[i * CHANNELS + c] * g);
            }
            g_trace_fade_in = g_trace_fade_in > count ? g_trace_fade_in - count : 0;
            from = faded;
        }
        fwrite(from, sizeof(int16) * CHANNELS, (size_t)count, f);
        done += count;
    }
    fflush(f);
}

/* `queued` bytes were never heard: take them back off, fade out what was heard before them as the
 * gain went down, and fade in what comes next. */
static void TraceDrop(long queued, int rate) {
    FILE *f = TracePcmFile();
    if (!f)
        return;
    const long frame = (long)(sizeof(int16) * CHANNELS);
    long end = ftell(f) - queued;
    end = end < 0 ? 0 : end - end % frame;
    const long fade = lround(rate / (kFramesPerSecond * kFadeStep));
    long first = end - fade * frame < 0 ? 0 : end - fade * frame;
    long count = (end - first) / frame;
    int16 *tail = (int16 *)malloc((size_t)(count > 0 ? count : 1) * (size_t)frame);
    if (tail && count > 0 && fseek(f, first, SEEK_SET) == 0 && fread(tail, (size_t)frame, (size_t)count, f) == (size_t)count) {
        for (long i = 0; i < count; i++) {
            float g = TraceRamp(count - i, count);
            for (int c = 0; c < CHANNELS; c++)
                tail[i * CHANNELS + c] = (int16)lrintf(tail[i * CHANNELS + c] * g);
        }
        fseek(f, first, SEEK_SET);
        fwrite(tail, (size_t)frame, (size_t)count, f);
    }
    free(tail);
    fflush(f);
    TraceTruncate(f, end);
    fseek(f, end, SEEK_SET);
    g_trace_fade_in = g_trace_fade_length = end > 0 ? fade : 0;
}

static void FilteredPath(int part, int index, char *path, size_t size) {
    snprintf(path, size, "%s/loops/%s_f%d.pcm", g_audio_dir, kPartKeys[part], index);
}

static void CloseFiltered(void) {
    if (g_filtered_file)
        fclose(g_filtered_file);
    g_filtered_file = NULL;
    g_filtered_open = NULL;
}

/* `count` samples of a filtered stretch's render, from `at` samples in. */
static bool ReadFiltered(const AudioPart *p, const Filtered *f, long at, int16 *out, int count) {
    if (g_filtered_open != f) {
        CloseFiltered();
        char path[1200];
        FilteredPath((int)(p - g_parts), (int)(f - p->filtered), path, sizeof(path));
        g_filtered_file = fopen(path, "rb");
        if (!g_filtered_file)
            return false;
        g_filtered_open = f;
        g_filtered_position = -1;
    }
    if (g_filtered_position != at) {
        long offset = (long)sizeof(RenderedHeader) + at * (long)(CHANNELS * sizeof(int16));
        if (fseek(g_filtered_file, offset, SEEK_SET) != 0) {
            CloseFiltered();
            return false;
        }
    }
    if (fread(out, sizeof(int16) * CHANNELS, (size_t)count, g_filtered_file) != (size_t)count) {
        CloseFiltered();
        return false;
    }
    g_filtered_position = at + count;
    return true;
}

/* Decode until there's enough queued. While the clock is held, logical time goes back a
 * period each time it reaches the hold, so the music carries on. */
/* Development aid: with PVS_TRACE_AUDIO=1, each change of what plays: the recording, a filtered
 * stretch of it, or a loop's render, from which recording second. */
static void TraceSource(const AudioPart *p, double physical, double hold_for) {
    static int trace = -1;
    static char last[64];
    if (trace < 0)
        trace = getenv("PVS_TRACE_AUDIO") != NULL;
    if (!trace)
        return;
    char what[64] = "recording";
    if (g_filtered)
        snprintf(what, sizeof(what), "filtered");
    for (int i = 0; i < p->loop_count && g_rendered; i++) {
        if ((const void *)g_rendered == SDL_GetAtomicPointer((void **)&p->loops[i].rendered))
            snprintf(what, sizeof(what), "loop %d%s", i, LoopAt(p, g_logical) == &p->loops[i] ? "" : " (the scene's)");
    }
    if (g_scripted)
        strncat(what, ", scripted", sizeof(what) - strlen(what) - 1);
    if (strcmp(what, last) != 0)
        fprintf(stderr, "[audio] from %.2f: %s, %.1f s\n", g_logical, what, hold_for);
    snprintf(last, sizeof(last), "%s", what);
    (void)physical;
}

static void FillQueue(const AudioPart *p, const Loop *hold_loop, double hold_at) {
    const int rate = p->recording.sample_rate;
    while (QueuedSeconds(p) < kQueueSeconds && !(p->stop_at > 0 && g_logical >= p->stop_at)) {
        if (hold_loop && g_logical >= hold_at) {
            g_logical = round((g_logical - hold_loop->period) * rate) / rate;
            g_block_samples = 0;
        }
        if (g_block_samples <= 0) {
            double hold_for;
            const AudioPart *from;
            double physical = PhysicalMedia(p, g_logical, hold_loop, &from, &hold_for);
            if (hold_loop && g_logical + hold_for > hold_at)
                hold_for = hold_at - g_logical;
            TraceSource(p, physical, hold_for);
            if (!g_rendered && !g_filtered)
                ReaderSeek(&g_reader, &from->recording, rate, physical);
            /* Another source, or another place in the same one: the wave won't carry on. */
            const void *source = g_rendered ? (const void *)g_rendered : g_filtered ? (const void *)g_filtered : (const void *)from;
            const double at = g_rendered ? (double)g_rendered_at / rate : g_filtered ? (double)g_filtered_at / rate : physical;
            if (g_have_last && (source != g_source || fabs(at - g_source_end) > 1.5 / rate)) {
                g_splice_length = (int)(kSpliceSeconds * rate) < SPLICE_MOST ? (int)(kSpliceSeconds * rate) : SPLICE_MOST;
                g_splice_left = -1;  /* set from the first samples that come */
            }
            g_source = source;
            g_source_end = at;
            g_block_samples = lround(hold_for * rate);
            if (g_block_samples < 1)
                g_block_samples = 1;
        }
        int take;
        const int16 *out;
        if (g_rendered) {
            long left = g_rendered_length - g_rendered_at;
            if (left < g_block_samples)
                g_block_samples = left > 0 ? left : 0;
            if (g_block_samples <= 0)
                continue;
            take = g_block_samples < RENDERED_BLOCK_SAMPLES ? (int)g_block_samples : RENDERED_BLOCK_SAMPLES;
            out = g_rendered + g_rendered_at * CHANNELS;
            g_rendered_at += take;
        } else if (g_filtered) {
            static int16 pcm[RENDERED_BLOCK_SAMPLES * CHANNELS];
            long left = g_filtered->samples - g_filtered_at;
            if (left < g_block_samples)
                g_block_samples = left > 0 ? left : 0;
            if (g_block_samples <= 0)
                continue;
            take = g_block_samples < RENDERED_BLOCK_SAMPLES ? (int)g_block_samples : RENDERED_BLOCK_SAMPLES;
            if (!ReadFiltered(p, g_filtered, g_filtered_at, pcm, take)) {
                /* Gone from the disk: the recording as it is will do. */
                SDL_SetAtomicInt(&g_filtered->ready, 0);
                g_filtered = NULL;
                g_block_samples = 0;
                continue;
            }
            out = pcm;
            g_filtered_at += take;
        } else {
            int16 *pcm;
            take = ReaderRead(&g_reader, &pcm, g_block_samples < READER_READY_SAMPLES ? (int)g_block_samples : READER_READY_SAMPLES);
            if (!take)
                return;
            if (g_read_gain[0] != 1.0f || g_read_gain[1] != 1.0f) {
                for (int i = 0; i < take * CHANNELS; i++) {
                    float value = pcm[i] * g_read_gain[i % CHANNELS];
                    pcm[i] = (int16)lrintf(value > 32767.0f ? 32767.0f : value < -32768.0f ? -32768.0f : value);
                }
            }
            out = pcm;
        }
        if (g_splice_left) {
            static int16 eased[SPLICE_MOST * CHANNELS];
            if (g_splice_left < 0) {
                g_splice_left = g_splice_length;
                for (int c = 0; c < CHANNELS; c++)
                    g_splice_step[c] = (float)(g_last_out[c] - out[c]);
            }
            /* Only as many as are eased go out now; the rest of what was read waits a turn. */
            const int eased_count = take < g_splice_left ? take : g_splice_left;
            for (int i = 0; i < eased_count; i++) {
                const float share = (float)(g_splice_left - i) / (float)g_splice_length;
                for (int c = 0; c < CHANNELS; c++) {
                    const float value = out[i * CHANNELS + c] + g_splice_step[c] * share;
                    eased[i * CHANNELS + c] = (int16)lrintf(value > 32767.0f ? 32767.0f : value < -32768.0f ? -32768.0f : value);
                }
            }
            g_splice_left -= eased_count;
            SDL_PutAudioStreamData(g_stream, eased, eased_count * CHANNELS * (int)sizeof(int16));
            TracePcm(eased, eased_count);
            if (eased_count < take) {
                SDL_PutAudioStreamData(g_stream, out + eased_count * CHANNELS, (take - eased_count) * CHANNELS * (int)sizeof(int16));
                TracePcm(out + eased_count * CHANNELS, take - eased_count);
            }
        } else {
            SDL_PutAudioStreamData(g_stream, out, take * CHANNELS * (int)sizeof(int16));
            TracePcm(out, take);
        }
        for (int c = 0; c < CHANNELS; c++)
            g_last_out[c] = out[(take - 1) * CHANNELS + c];
        g_have_last = true;
        g_source_end += (double)take / rate;
        g_steady_queued += take;
        g_logical += (double)take / rate;
        g_block_samples -= take;
    }
}

/* ---- the background render -------------------------------------------------------- */

static uint32 HashBytes(uint32 hash, const void *bytes, size_t size) {
    const uint8 *at = (const uint8 *)bytes;
    for (size_t i = 0; i < size; i++)
        hash = (hash ^ at[i]) * 16777619u;
    return hash;
}

/* `tracked` for a render that takes cued sounds off by their tracks: a scripted stretch's. */
static uint32 HashSounds(uint32 hash, const CleanSounds *set, bool tracked) {
    for (int i = 0; set && i < set->count + set->long_count; i++) {
        const CleanSound *sound = i < set->count ? &set->sounds[i] : &set->longs[i - set->count];
        hash = HashBytes(hash, sound->name, strlen(sound->name));
        hash = HashBytes(hash, &sound->core, sizeof(sound->core));
        hash = HashBytes(hash, &sound->typing, sizeof(sound->typing));
        hash = HashBytes(hash, sound->hz, sizeof(float) * (size_t)sound->count);
        hash = HashBytes(hash, sound->db, sizeof(float) * (size_t)sound->count);
    }
    for (int i = 0; set && i < set->wide_count; i++) {
        const CleanWide *wide = &set->wides[i];
        hash = HashBytes(hash, wide->name, strlen(wide->name));
        hash = HashBytes(hash, &wide->ring, sizeof(wide->ring));
        hash = HashBytes(hash, wide->hz, sizeof(float) * (size_t)wide->count);
        hash = HashBytes(hash, wide->db, sizeof(float) * (size_t)wide->count);
    }
    for (int i = 0; set && tracked && i < set->tracked_count; i++) {
        const CleanTracked *tracked = &set->tracked[i];
        hash = HashBytes(hash, tracked->name, strlen(tracked->name));
        hash = HashBytes(hash, tracked->tracks, sizeof(CleanTrack) * (size_t)tracked->count);
    }
    return hash;
}

/* Changes whenever the numbers behind a render do, so an old file isn't used. */
static uint32 LoopKey(const AudioPart *p, const Loop *loop) {
    uint32 hash = 2166136261u;
    const int version = RENDER_VERSION;
    hash = HashBytes(hash, &version, sizeof(version));
    hash = HashBytes(hash, &p->recording.sample_rate, sizeof(int));
    hash = HashBytes(hash, &loop->period, sizeof(double));
    if (loop->fade > 0)
        hash = HashBytes(hash, &loop->fade, sizeof(double));
    for (int i = 0; i < loop->patch_count; i++) {
        const RenderPatch *patch = &loop->patches[i];
        hash = HashBytes(hash, &patch->from, sizeof(double));
        hash = HashBytes(hash, &patch->to, sizeof(double));
        hash = HashBytes(hash, patch->lines, sizeof(float) * (size_t)patch->line_count);
    }
    for (int i = 0; i < loop->take_count; i++) {
        const Take *take = &loop->takes[i];
        hash = HashBytes(hash, &take->phase, sizeof(double));
        hash = HashBytes(hash, &take->source, sizeof(double));
        hash = HashBytes(hash, &take->part, sizeof(int));
        hash = HashBytes(hash, take->gain, sizeof(take->gain));
    }
    for (int part = 0; part < PART_COUNT; part++) {
        if (loop->has_tone[part]) {
            hash = HashBytes(hash, &part, sizeof(part));
            hash = HashBytes(hash, loop->tone[part], sizeof(loop->tone[part]));
        }
    }
    for (int i = 0; i < loop->as_is_count; i++)
        hash = HashBytes(hash, &loop->as_is[i], sizeof(RenderRange));
    for (int i = 0; i < loop->borrow_count; i++)
        hash = HashBytes(hash, &loop->borrows[i], sizeof(RenderBorrow));
    if (Cleans(loop)) {
        const CleanPlan *clean = &loop->clean;
        hash = HashBytes(hash, &clean->runs, sizeof(clean->runs));
        hash = HashBytes(hash, &clean->runs_lower, sizeof(clean->runs_lower));
        hash = HashBytes(hash, clean->own, sizeof(double) * (size_t)clean->own_count);
        for (int i = 0; i < clean->cue_count; i++) {
            hash = HashBytes(hash, clean->cues[i].name, strlen(clean->cues[i].name));
            hash = HashBytes(hash, &clean->cues[i].at, sizeof(double));
        }
        hash = HashBytes(hash, &clean->filter, sizeof(clean->filter));
        hash = HashBytes(hash, &clean->long_sounds, sizeof(clean->long_sounds));
        hash = HashBytes(hash, clean->copies, sizeof(double) * (size_t)clean->copy_count);
        if (clean->copy_count && clean->runs)
            hash = HashBytes(hash, "runs first", 10);
        for (int i = 0; i < clean->copy_count; i++) {
            if (clean->copy_bass[i])
                hash = HashBytes(hash, &i, sizeof(i));
        }
        hash = HashBytes(hash, clean->bars, sizeof(double) * (size_t)clean->bar_count);
        if (clean->runs || clean->filter || clean->long_sounds)
            hash = HashSounds(hash, clean->sounds, false);
    }
    for (int i = 0; i < loop->pass_count; i++) {
        const RenderPass *pass = &loop->passes[i];
        hash = HashBytes(hash, &pass->from->frame_count, sizeof(int));
        hash = HashBytes(hash, pass->gain, sizeof(pass->gain));
        hash = HashBytes(hash, pass->segments, sizeof(RenderSegment) * (size_t)pass->segment_count);
    }
    return hash;
}

/* Whether a cue is in a piece or the margin rendered with it. */
static bool CueNear(const AudioPart *p, const Filtered *f, const CleanCue *cue) {
    const int rate = p->recording.sample_rate;
    return cue->at * rate >= f->first - kFilteredMargin * rate && cue->at * rate < f->first + f->samples + kFilteredMargin * rate;
}

static uint32 FilteredKey(const AudioPart *p, const Filtered *f) {
    uint32 hash = 2166136261u;
    const int version = RENDER_VERSION;
    const double margin = kFilteredMargin, edge = kFilteredEdge;
    const int64_t first = f->first, samples = f->samples;  /* the same size everywhere, unlike long */
    hash = HashBytes(hash, "filter", 6);
    hash = HashBytes(hash, &version, sizeof(version));
    hash = HashBytes(hash, &p->recording.sample_rate, sizeof(int));
    hash = HashBytes(hash, &p->recording.frame_count, sizeof(int));
    hash = HashBytes(hash, &first, sizeof(first));
    hash = HashBytes(hash, &samples, sizeof(samples));
    hash = HashBytes(hash, &f->opens, sizeof(f->opens));
    hash = HashBytes(hash, &f->closes, sizeof(f->closes));
    hash = HashBytes(hash, &f->scripted, sizeof(f->scripted));
    if (f->scripted)
        hash = HashBytes(hash, "seeded, runs then tracks, by each", 33);
    hash = HashBytes(hash, &margin, sizeof(margin));
    hash = HashBytes(hash, &edge, sizeof(edge));
    for (int i = 0; i < p->cue_count; i++) {
        if (CueNear(p, f, &p->cues[i])) {
            hash = HashBytes(hash, p->cues[i].name, strlen(p->cues[i].name));
            hash = HashBytes(hash, &p->cues[i].at, sizeof(double));
        }
    }
    return HashSounds(hash, &g_sounds[p - g_parts], f->scripted);
}

static bool ReadHeader(FILE *f, uint32 key, long samples, int rate) {
    RenderedHeader header;
    return fread(&header, sizeof(header), 1, f) == 1 && memcmp(header.magic, "PVSL", 4) == 0 && header.key == key &&
           header.samples == (uint32)samples && header.rate == (uint32)rate;
}

/* A filtered stretch's render is there and up to date. It isn't read until it plays. */
static bool HaveFiltered(const char *path, uint32 key, long samples, int rate) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    bool ok = ReadHeader(f, key, samples, rate) && fseek(f, 0, SEEK_END) == 0 &&
              ftell(f) == (long)sizeof(RenderedHeader) + samples * (long)(CHANNELS * sizeof(int16));
    fclose(f);
    return ok;
}

static int16 *LoadRendered(const char *path, uint32 key, long samples, int rate) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    int16 *pcm = NULL;
    if (ReadHeader(f, key, samples, rate)) {
        size_t size = (size_t)(samples * CHANNELS) * sizeof(int16);
        pcm = (int16 *)malloc(size);
        if (pcm && fread(pcm, 1, size, f) != size) {
            free(pcm);
            pcm = NULL;
        }
    }
    fclose(f);
    return pcm;
}

static void SaveRendered(const char *path, const int16 *pcm, uint32 key, long samples, int rate) {
    char temporary[1300];
    snprintf(temporary, sizeof(temporary), "%s.tmp", path);
    FILE *f = fopen(temporary, "wb");
    if (!f)
        return;
    RenderedHeader header = {{'P', 'V', 'S', 'L'}, key, (uint32)samples, (uint32)rate};
    bool wrote = fwrite(&header, sizeof(header), 1, f) == 1 &&
                 (!samples || fwrite(pcm, sizeof(int16) * CHANNELS, (size_t)samples, f) == (size_t)samples);
    fclose(f);
    if (wrote)
        SDL_RenamePath(temporary, path);
    else
        SDL_RemovePath(temporary);
}

static bool RenderStopping(void) { return SDL_GetAtomicInt(&g_render_stop) != 0; }

static int16 *RenderLoop(const AudioPart *p, const Loop *loop, long samples) {
    int rate = p->recording.sample_rate;
    /* It's the same render or none: without a recording, the takes are still fine. */
    for (int i = 0; i < loop->pass_count; i++) {
        if (!loop->passes[i].from->frame_count)
            return NULL;
    }
    RenderTake *takes = (RenderTake *)malloc(sizeof(RenderTake) * (size_t)loop->take_count);
    if (!takes)
        return NULL;
    bool have_all = true;
    for (int i = 0; i < loop->take_count; i++) {
        const Take *take = &loop->takes[i];
        const AudioPart *from = take->part >= 0 ? &g_parts[take->part] : p;
        have_all = have_all && from->loaded;
        const float *tone = take->part >= 0 && loop->has_tone[take->part] ? loop->tone[take->part] : NULL;
        takes[i] = (RenderTake){take->phase, take->length, take->source, &from->recording, {take->gain[0], take->gain[1]}, tone};
    }
    RenderPlan plan = {rate, samples, takes, loop->take_count, loop->passes, loop->pass_count, loop->fade,
                       loop->patches, loop->patch_count, loop->as_is, loop->as_is_count, Cleans(loop) ? &loop->clean : NULL,
                       loop->borrows, loop->borrow_count};
    int16 *pcm = have_all ? LoopRender(&plan, RenderStopping) : NULL;
    free(takes);
    return pcm;
}

/* A filtered stretch: the recording from a little before it to a little after, with the original
 * player's sounds taken off, keeping only the stretch. Where the stretch starts and ends, rather
 * than where it's only cut into pieces, it crosses from the recording as it is and back. */
/* The stretch cleaned, or NULL with *as_it_is set if the cleaning found nothing to change. A scripted
 * stretch has voices in it, and the game's own sounds: only runs of typing and the cursor's blips
 * come off, which the game makes itself there (AudioRecordingCoversEffect). That stage leaves a voice
 * alone; the filter and the long sounds don't always. */
static int16 *RenderFiltered(const AudioPart *p, const Filtered *f, bool *as_it_is) {
    const int rate = p->recording.sample_rate;
    const long margin = lround(kFilteredMargin * rate), edge = lround(kFilteredEdge * rate);
    const long lead = f->first < margin ? f->first : margin, total = lead + f->samples + margin;
    int16 *raw = (int16 *)malloc((size_t)(total * CHANNELS) * sizeof(int16));
    float *audio = (float *)malloc((size_t)(total * CHANNELS) * sizeof(float));
    Reader *reader = (Reader *)malloc(sizeof(Reader));
    int16 *result = NULL;
    CleanCue *cues = NULL;
    int cue_count = 0;
    if (!raw || !audio || !reader || f->samples <= 2 * edge)
        goto done;
    ReaderReset(reader);
    ReaderSeek(reader, &p->recording, rate, (double)(f->first - lead) / rate);
    for (long done = 0; done < total;) {
        int16 *pcm;
        int got = ReaderRead(reader, &pcm, total - done > READER_READY_SAMPLES ? READER_READY_SAMPLES : (int)(total - done));
        if (!got) {
            memset(raw + done * CHANNELS, 0, (size_t)((total - done) * CHANNELS) * sizeof(int16));
            break;
        }
        memcpy(raw + done * CHANNELS, pcm, (size_t)(got * CHANNELS) * sizeof(int16));
        done += got;
    }
    for (long n = 0; n < total * CHANNELS; n++)
        audio[n] = raw[n] / 32768.0f;
    /* Speech is left out of a filtered stretch, so the lower bar is safe there. A scripted one has
     * voices: there it counts only in runs that are surely typing. */
    CleanPlan plan = {.runs = true, .runs_lower = true, .runs_seeded = f->scripted, .filter = !f->scripted,
                      .long_sounds = !f->scripted, .sounds = &g_sounds[p - g_parts]};
    /* What the game is known to sound here, in seconds from where this audio starts. */
    for (int i = 0; i < p->cue_count; i++)
        cue_count += CueNear(p, f, &p->cues[i]);
    cues = cue_count ? (CleanCue *)malloc(sizeof(CleanCue) * (size_t)cue_count) : NULL;
    for (int i = 0; cues && i < p->cue_count; i++) {
        if (CueNear(p, f, &p->cues[i])) {
            cues[plan.cue_count] = p->cues[i];
            cues[plan.cue_count++].at -= (double)(f->first - lead) / rate;
        }
    }
    plan.cues = cues;
    if (!CleanStretch(&plan, audio, total, rate, RenderStopping))
        goto done;
    bool changed = false;
    for (long n = lead * CHANNELS; n < (lead + f->samples) * CHANNELS && !changed; n++)
        changed = lrintf(audio[n] * 32768.0f) != raw[n];
    if (!changed) {
        *as_it_is = true;
        goto done;
    }
    result = (int16 *)malloc((size_t)(f->samples * CHANNELS) * sizeof(int16));
    for (long n = 0; result && n < f->samples; n++) {
        float mix = 1.0f;
        if (f->opens && n < edge)
            mix = (float)n / (float)edge;
        if (f->closes && f->samples - 1 - n < edge)
            mix = fminf(mix, (float)(f->samples - 1 - n) / (float)edge);
        for (int c = 0; c < CHANNELS; c++) {
            const long at = (lead + n) * CHANNELS + c;
            float value = (audio[at] * mix + raw[at] / 32768.0f * (1.0f - mix)) * 32768.0f;
            result[n * CHANNELS + c] = (int16)lrintf(value > 32767.0f ? 32767.0f : value < -32768.0f ? -32768.0f : value);
        }
    }
done:
    free(raw);
    free(audio);
    free(reader);
    free(cues);
    return result;
}

static bool RendersLoop(const Loop *loop) { return loop->take_count && (loop->pass_count >= 2 || loop->fade > 0); }

static void LoopPath(int part, int index, char *path, size_t size) {
    snprintf(path, size, "%s/loops/%s_%d.pcm", g_audio_dir, kPartKeys[part], index);
}

/* A loop's render from the disk, or else made now if `make`. True once it's in place. */
static bool PrepareLoop(int part, int index, bool make) {
    const AudioPart *p = &g_parts[part];
    Loop *loop = (Loop *)&p->loops[index];
    if (SDL_GetAtomicPointer((void **)&loop->rendered))
        return true;
    const int rate = p->recording.sample_rate;
    const long samples = lround(loop->period * rate);
    const uint32 key = LoopKey(p, loop);
    char path[1200];
    LoopPath(part, index, path, sizeof(path));
    int16 *pcm = LoadRendered(path, key, samples, rate);
    if (!pcm && make) {
        Uint64 began = SDL_GetTicks();
        pcm = RenderLoop(p, loop, samples);
        if (pcm) {
            SaveRendered(path, pcm, key, samples, rate);
            fprintf(stderr, "[audio] rendered %s loop %d in %.1f s\n", kPartKeys[part], index, (SDL_GetTicks() - began) / 1000.0);
        }
    }
    if (pcm)
        SDL_SetAtomicPointer(&loop->rendered, pcm);
    return pcm != NULL;
}

/* The same for a filtered stretch, which stays on the disk. */
static bool PrepareFiltered(int part, int index, bool make) {
    AudioPart *p = &g_parts[part];
    Filtered *f = &p->filtered[index];
    if (SDL_GetAtomicInt(&f->ready))
        return true;
    const int rate = p->recording.sample_rate;
    const uint32 key = FilteredKey(p, f);
    char path[1200];
    FilteredPath(part, index, path, sizeof(path));
    /* A render with nothing in it says the cleaning found nothing: the recording plays as it is. */
    int have = HaveFiltered(path, key, f->samples, rate) ? FILTERED_RENDERED : HaveFiltered(path, key, 0, rate) ? FILTERED_AS_IT_IS : 0;
    if (!have && make) {
        Uint64 began = SDL_GetTicks();
        bool as_it_is = false;
        int16 *pcm = RenderFiltered(p, f, &as_it_is);
        if (pcm || as_it_is) {
            const long samples = pcm ? f->samples : 0;
            SaveRendered(path, pcm, key, samples, rate);
            free(pcm);
            have = !HaveFiltered(path, key, samples, rate) ? 0 : pcm ? FILTERED_RENDERED : FILTERED_AS_IT_IS;
            fprintf(stderr, "[audio] %s %s %.1f-%.1f in %.1f s%s\n", f->scripted ? "scripted" : "filtered", kPartKeys[part], f->from,
                    f->to, (SDL_GetTicks() - began) / 1000.0, as_it_is ? ": nothing found" : "");
        }
    }
    if (have)
        SDL_SetAtomicInt(&f->ready, have);
    return have != 0;
}

/* Reads only what doesn't change once loaded, and hands each result over atomically. First
 * whatever's on the disk already, then the rest, from the part being played, in the order
 * they're heard. */
static int SDLCALL RenderThread(void *unused) {
    (void)unused;
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_LOW);
    char folder[1100];
    snprintf(folder, sizeof(folder), "%s/loops", g_audio_dir);
    SDL_CreateDirectory(folder);
    for (int make = 0; make < 2; make++) {
        for (int step = 0; step < PART_COUNT; step++) {
            const int part = (g_first_to_render + step) % PART_COUNT;
            const AudioPart *p = &g_parts[part];
            if (!p->loaded)
                continue;
            int loop = 0, filtered = 0;
            while (!RenderStopping()) {
                while (loop < p->loop_count && !RendersLoop(&p->loops[loop]))
                    loop++;
                bool loops_left = loop < p->loop_count, filtered_left = filtered < p->filtered_count;
                if (!loops_left && !filtered_left)
                    break;
                if (loops_left && (!filtered_left || p->loops[loop].start <= p->filtered[filtered].from))
                    PrepareLoop(part, loop++, make);
                else
                    PrepareFiltered(part, filtered++, make);
            }
        }
    }
    return 0;
}

static void StartRendering(int part) {
    static bool started;
    if (started)
        return;
    started = true;
    g_first_to_render = part;
    for (int part = 0; part < PART_COUNT; part++)
        LoadPart(part);
    g_render_thread = SDL_CreateThread(RenderThread, "loop render", NULL);
    /* Development aid: PVS_RENDER_ONLY=1 renders whatever's missing, then exits. */
    if (getenv("PVS_RENDER_ONLY")) {
        SDL_WaitThread(g_render_thread, NULL);
        exit(0);
    }
}

static void SetGain(float target) {
    if (g_gain < target)
        g_gain = g_gain + kFadeStep < target ? g_gain + kFadeStep : target;
    else if (g_gain > target)
        g_gain = g_gain - kFadeStep > target ? g_gain - kFadeStep : target;
    SDL_SetAudioStreamGain(g_stream, g_gain * (1.0f - g_soundtrack));
}

static void Silence(void) {
    ClearQueue();
    g_positioned = false;
}

/* The clock second a scene starts at, from its script, or -1. */
static int SceneStart(int scene) {
    uint32 addr = scene > 0 ? ScriptScene(scene) : 0;
    if (!addr || *RomPtr(addr + 3) != OP_SYNC_CLOCK)
        return -1;
    const uint8 *start = RomPtr(addr + 4);
    return start[0] | start[1] << 8;
}

/* Behind the screen at the end of a part, the clock runs on and wraps round to 00:00, which
 * would start the broadcast again from the top. That scene started long after a wrapped clock. */
static bool PastTheEnd(const uint8 *ram, double clock) {
    int start = SceneStart(WramRead16(ram, WRAM_SCENE_NUMBER));
    return start >= 0 && clock + kWrappedSeconds < start;
}

/* The scene's music: of the loops that play while the scene is on, the nearest to now. The
 * broadcast doesn't always change its music with the scene, and some scenes start their loop
 * well into the player's turn; in the turn, the scene's own music plays from the start. Not the
 * opening suite, whose sections the broadcast plays in its own order before the loop. */
static const Loop *SceneLoop(const AudioPart *p, const uint8 *ram, double media) {
    int scene = WramRead16(ram, WRAM_SCENE_NUMBER);
    int start = SceneStart(scene), next = SceneStart(scene + 1);
    if (start < 0)
        return NULL;
    double from = ClockToMedia(p, start), to = next > start ? ClockToMedia(p, next) : 1e9;
    const Loop *best = NULL;
    double best_gap = 1e9;
    for (int i = 0; i < p->loop_count; i++) {
        const Loop *loop = &p->loops[i];
        if (loop->suite || loop->end <= from || loop->start >= to)
            continue;
        double gap = media < loop->start ? loop->start - media : media >= loop->end ? media - loop->end : 0;
        if (gap < best_gap) {
            best = loop;
            best_gap = gap;
        }
    }
    return best;
}

/* The music a moment plays: a loop's, or none for the recording outside any loop. */
static const Loop *MusicAt(const AudioPart *p, double media, bool scripted, const Loop *scene_loop) {
    const Loop *loop = LoopAt(p, media);
    return loop || scripted ? loop : scene_loop;
}

/* Development aid: PVS_TRACE_TURNS=1 prints each change between the player's turn, where their
 * own sounds play live, and a scripted stretch, where the recording's sounds stand in for them. */
static bool Scripted(const uint8 *ram);

static void TraceTurns(const uint8 *ram, int part, double clock, double media) {
    static int enabled = -1, last = -1, last_part = -1;
    if (enabled < 0)
        enabled = getenv("PVS_TRACE_TURNS") != NULL;
    if (!enabled)
        return;
    int players = !Scripted(ram);
    if (players != last || part != last_part)
        fprintf(stderr, "[turns] %s clock %.2f media %.2f %s\n", kPartKeys[part], clock, media, players ? "player" : "scripted");
    last = players;
    last_part = part;
}

void AudioOnFrame(const uint8 *ram, int part, bool clock_held, bool turbo) {
    if (!g_use_recording || !LoadPart(part)) {
        SoundtrackStop();
        g_soundtrack = 0;
        if (g_stream)
            SDL_ClearAudioStream(g_stream);
        g_current_part = -1;
        return;
    }
    const AudioPart *p = &g_parts[part];
    if (!OpenStream(p->recording.sample_rate))
        return;
    StartRendering(part);
    if (part != g_current_part) {
        g_current_part = part;
        g_positioned = false;
    }
    /* The clock's first packet says one second before the start. */
    bool started = ram[WRAM_HOUR] >= BROADCAST_HOUR && (ram[WRAM_CLOCK_FLAGS] & CLOCK_MINUTE_ROLLED);
    /* A minute is 3606 frames, so counting frames keeps this smooth across each minute. */
    double clock = (ram[WRAM_MINUTE] * FRAMES_PER_MINUTE + ram[WRAM_SECOND] * 60 + ram[WRAM_FRAME]) / kFramesPerSecond;
    double media = ClockToMedia(p, clock);
    if (started)
        TraceTurns(ram, part, clock, media);
    if (Steady()) {
        const double played = p->recording.sample_rate / kFramesPerSecond * g_steady_ratio;
        const double left = g_steady_queued > played ? g_steady_queued - played : 0;
        SDL_ClearAudioStream(g_stream);
        g_steady_queued = left;
        turbo = false;
    }
    if (!started || turbo || media < 0 || PastTheEnd(ram, clock)) {
        SoundtrackStop();
        g_soundtrack = 0;
        Silence();
        return;
    }
    if (p->stop_at > 0 && media >= p->stop_at) {
        /* What's queued can finish: the recording has faded to nothing by here. */
        g_positioned = false;
        return;
    }
    /* Who has the turn decides what plays; when that changes, decide again from here, and dip
     * through silence if the music itself changes. */
    bool scripted = !PacingPlayersTurn(ram);
    const Loop *scene_loop = scripted ? NULL : SceneLoop(p, ram, media);
    /* As a scene changes, the turn flickers for a few frames: only a change that holds counts. */
    static bool seen_scripted;
    static const Loop *seen_loop;
    static int steady;
    if (scripted != seen_scripted || scene_loop != seen_loop) {
        seen_scripted = scripted;
        seen_loop = scene_loop;
        steady = 0;
    } else if (steady < kSteadyFrames) {
        steady++;
    }
    if ((steady >= kSteadyFrames || !g_positioned) && (scripted != g_scripted || scene_loop != g_scene_loop)) {
        if (g_positioned && MusicAt(p, media, g_scripted, g_scene_loop) != MusicAt(p, media, scripted, scene_loop))
            g_dip_pending = true;
        else
            g_block_samples = 0;
        g_scripted = scripted;
        g_scene_loop = scene_loop;
    }
    const Loop *hold_loop = clock_held ? (LoopAt(p, media) ? LoopAt(p, media) : scene_loop) : NULL;
    /* A soundtrack version, once the scene's opening dialogue is over, until just before the
     * next long stretch of it or the scene moving on. A hold keeps it going. */
    static const double kSoundtrackFade = 1.5;
    const Loop *scene = hold_loop ? hold_loop : LoopAt(p, media);
    bool replace = scene && (clock_held || (media >= scene->opening_ends && media < scene->closing_starts - kSoundtrackFade));
    g_soundtrack = SoundtrackOnFrame(part, replace ? (int)(scene - p->loops) : -1);
    if (clock_held && !hold_loop) {
        /* No music to go round at this hold, so fade to quiet and pick up afterwards. */
        SetGain(0.0f);
        if (g_gain == 0.0f) {
            Silence();
            return;
        }
    } else if (!g_positioned) {
        Reposition(p, media);
        SetGain(1.0f);
    } else if (g_dip_pending) {
        SetGain(0.0f);
        if (g_gain == 0.0f) {
            if (getenv("PVS_TRACE_AUDIO"))
                fprintf(stderr, "[audio] dip at %.2f: the music changes\n", media);
            Reposition(p, media);
            g_dip_pending = false;
        }
    } else if (!clock_held) {
        double error = PlayingMedia(p) - media;
        if (fabs(error) > kResyncSeconds) {
            /* Dip through silence rather than cut, as this can be a whole loop away. */
            SetGain(0.0f);
            if (g_gain == 0.0f) {
                if (getenv("PVS_TRACE_AUDIO"))
                    fprintf(stderr, "[audio] resync at %.2f: playing %+.2f s off the clock\n", media, error);
                Reposition(p, media);
            }
        } else {
            SetGain(1.0f);
            float nudge = 0.0f;
            if (fabs(error) >= kNudgeSeconds) {
                nudge = kNudgeRatio + kNudgeMore * (float)(fabs(error) - kNudgeSeconds);
                nudge = nudge > kNudgeMost ? kNudgeMost : nudge;
            }
            g_steady_ratio = error > 0 ? 1.0f - nudge : 1.0f + nudge;
            SDL_SetAudioStreamFrequencyRatio(g_stream, g_steady_ratio);
        }
    } else {
        SetGain(1.0f);
    }
    SDL_SetAudioStreamGain(g_stream, g_gain * (1.0f - g_soundtrack));
    FillQueue(p, hold_loop, media);
    /* Development aid: PVS_TRACE_AUDIO=1 shows how closely playback follows the clock. */
    static int trace = -1, frames;
    if (trace < 0)
        trace = getenv("PVS_TRACE_AUDIO") != NULL;
    if (trace && frames++ % 600 == 0)
        fprintf(stderr, "[audio] clock %.2f wants media %.2f, playing %.2f, queue %.3f\n", clock, media,
                PlayingMedia(p), QueuedSeconds(p));
}

/* Where the recording is by the clock in WRAM, or a long way off if it isn't playing. */
static double CurrentMedia(const uint8 *ram) {
    if (g_current_part < 0)
        return 1e9;
    return ClockToMedia(&g_parts[g_current_part],
                        (ram[WRAM_MINUTE] * FRAMES_PER_MINUTE + ram[WRAM_SECOND] * 60 + ram[WRAM_FRAME]) / kFramesPerSecond);
}

static bool RecordingIsLive(const uint8 *ram) {
    if (g_current_part < 0)
        return false;
    const AudioPart *p = &g_parts[g_current_part];
    return p->live_from <= 0 || CurrentMedia(ram) < p->live_from;
}

/* The recording is playing a stretch where the game runs its script: what's on it is the game's own. */
static bool Scripted(const uint8 *ram) { return RecordingIsLive(ram) && !PacingPlayersTurn(ram); }

/* Whether the cleaning has been over the recording here, so that what it takes off is off. */
static bool CleanedAt(const AudioPart *p, double media) {
    const long at = lround(media * p->recording.sample_rate);
    for (int i = 0; i < p->filtered_count; i++) {
        const Filtered *f = &p->filtered[i];
        if (at >= f->first && at < f->first + f->samples)
            return SDL_GetAtomicInt((SDL_AtomicInt *)&f->ready) != 0;
    }
    return false;
}

/* Whether a sound the game asks for in a scripted stretch is still on the recording there, which
 * then stands in for it. Once the stretch is rendered, the sounds the cleaning takes off are off,
 * and the game makes them itself: the text sounds and the cursor's blips, and with the part's cues
 * every short sound and every tracked one, the alarm and the jingles among them. */
static bool StillRecorded(const uint8 *ram, const char *name) {
    const AudioPart *p = &g_parts[g_current_part];
    const CleanSounds *set = &g_sounds[g_current_part];
    if (!CleanedAt(p, CurrentMedia(ram)))
        return true;
    if (p->cue_count && (CleanWideOf(set, name) || CleanTrackedOf(set, name)))
        return false;
    for (int i = 0; i < set->count; i++) {
        if (strcmp(set->sounds[i].name, name) == 0)
            return !CleanTakesOffInRuns(&set->sounds[i]);
    }
    return true;
}

bool AudioRecordingCoversMusic(const uint8 *ram, int music) {
    char name[8];
    snprintf(name, sizeof(name), "m%02d", music & 0xFF);
    return Scripted(ram) && StillRecorded(ram, name);
}

bool AudioTraceMedia(const uint8 *ram, double *media) {
    *media = CurrentMedia(ram);
    return Scripted(ram);
}

bool AudioRecordingCoversEffect(const uint8 *ram, int sound) {
    char name[8];
    snprintf(name, sizeof(name), "e%02d", sound & 0xFF);
    return Scripted(ram) && StillRecorded(ram, name);
}

void AudioSetSource(const char *source) { g_use_recording = strcmp(source, "rom") != 0; }

void AudioShutdown(void) {
    SoundtrackShutdown();
    SDL_SetAtomicInt(&g_render_stop, 1);
    if (g_render_thread)
        SDL_WaitThread(g_render_thread, NULL);
    g_render_thread = NULL;
    if (g_stream)
        SDL_DestroyAudioStream(g_stream);
    g_stream = NULL;
    CloseFiltered();
}
