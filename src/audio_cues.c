/* Reads data/cues: for each part, how the broadcast clock lines up with its recording, its loops and
 * their takes, and the stretches and sounds that need cleaning. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_parts.h"
#include "host_paths.h"
#include "numbers.h"

enum {
    MAX_PASS_SEGMENTS = 256,
    MAX_PATCH_LINES = 8,
    PATCH_GROW = 256,
};

static const double kFilteredPiece = 30.0;   /* seconds at most in each render, so the first is soon ready */

const char *const kPartKeys[PART_COUNT] = {"zen", "chu", "kou"};
AudioPart g_parts[PART_COUNT];
CleanSounds g_sounds[PART_COUNT];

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

bool CuesRead(int part, AudioPart *p) {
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
        } else if ((at = After(line, "music = ")) && ReadNumbers(at, n, 2, NULL) == 2 && p->music_count < MAX_KEPT) {
            p->music[p->music_count++] = (Kept){n[0], n[1]};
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
    for (int i = 0; i < p->loop_count; i++) {
        p->loops[i].opening_ends = OpeningEnds(p, &p->loops[i]);
        p->loops[i].closing_starts = ClosingStarts(p, &p->loops[i]);
    }
    return p->map_count > 0;
}
