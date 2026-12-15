/* The game's own cleaning (src/loop_clean.c) over a file, for trying it without the game:
 *
 *   cc -O2 -Isrc -Iminimp3 -Isnesrecomp/runner/src tools/analysis/clean/clean_file.c src/loop_clean.c \
 *      src/audio_reader.c -lm -o local/clean_file
 *   local/clean_file <part> <rate> <in.f32> <out.f32> [runs][,lower|,seeded][,filter][,long] [round|once] [cues]
 *
 * Audio is interleaved stereo float32. `round` treats it as a loop. `cues` is a file of
 * "<seconds in> <sound>" lines: sounds known to be there. Run from the repository root: the sounds
 * come from data/cues/sounds.toml. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "loop_clean.h"

static bool NeverStopping(void) { return false; }

static void ReadSounds(const char *part, CleanSounds *set) {
    FILE *f = fopen("data/cues/sounds.toml", "r");
    char line[1024];
    while (f && fgets(line, sizeof(line), f)) {
        char kind[8], key[8];
        CleanSound sound = {0};
        int used = 0;
        if (sscanf(line, "%7s = %7s %7s %lf%n", kind, key, sound.name, &sound.core, &used) != 4 || strcmp(key, part) != 0)
            continue;
        if (strcmp(kind, "pitches") == 0) {
            set->wides = (CleanWide *)realloc(set->wides, sizeof(CleanWide) * (size_t)(set->wide_count + 1));
            CleanWide *wide = &set->wides[set->wide_count++];
            memset(wide, 0, sizeof(*wide));
            snprintf(wide->name, sizeof(wide->name), "%s", sound.name);
            wide->ring = sound.core;
            const char *next = line + used;
            float step_hz, step_db;
            int read;
            while (wide->count < CLEAN_STEPS && sscanf(next, "%f:%f%n", &step_hz, &step_db, &read) == 2) {
                next += read;
                wide->hz[wide->count] = step_hz;
                wide->db[wide->count++] = step_db;
            }
            continue;
        }
        if (strcmp(kind, "track") == 0) {
            float to, track_hz, track_db;
            if (sscanf(line + used, "%f %f %f", &to, &track_hz, &track_db) != 3)
                continue;
            CleanTracked *tracked = (CleanTracked *)CleanTrackedOf(set, sound.name);
            if (!tracked) {
                set->tracked = (CleanTracked *)realloc(set->tracked, sizeof(CleanTracked) * (size_t)(set->tracked_count + 1));
                tracked = &set->tracked[set->tracked_count++];
                memset(tracked, 0, sizeof(*tracked));
                snprintf(tracked->name, sizeof(tracked->name), "%s", sound.name);
            }
            tracked->tracks = (CleanTrack *)realloc(tracked->tracks, sizeof(CleanTrack) * (size_t)(tracked->count + 1));
            tracked->tracks[tracked->count++] = (CleanTrack){(float)sound.core, to, track_hz, track_db};
            continue;
        }
        const bool is_long = strcmp(kind, "long") == 0;
        if (!is_long && strcmp(kind, "sound") != 0 && strcmp(kind, "typing") != 0)
            continue;
        sound.typing = strcmp(kind, "typing") == 0;
        const char *at = line + used;
        float hz, db;
        int more;
        while (sound.count < CLEAN_PITCHES && sscanf(at, "%f%n", &hz, &more) == 1) {
            at += more;
            db = 0;
            if (*at == ':' && sscanf(at + 1, "%f%n", &db, &more) == 1)
                at += more + 1;
            sound.hz[sound.count] = hz;
            sound.db[sound.count++] = db;
        }
        CleanSound **list = is_long ? &set->longs : &set->sounds;
        int *count = is_long ? &set->long_count : &set->count;
        *list = (CleanSound *)realloc(*list, sizeof(CleanSound) * (size_t)(*count + 1));
        (*list)[(*count)++] = sound;
    }
    if (f)
        fclose(f);
}

int main(int argc, char **argv) {
    if (argc < 5) {
        fprintf(stderr, "usage: clean_file <part> <rate> <in.f32> <out.f32> [runs][,lower|,seeded][,filter][,long] [round|once] [cues]\n");
        return 2;
    }
    const int rate = atoi(argv[2]);
    const char *stages = argc > 5 ? argv[5] : "runs,filter,long";
    const bool round = argc > 6 && strcmp(argv[6], "round") == 0;
    CleanSounds sounds = {0};
    ReadSounds(argv[1], &sounds);
    FILE *in = fopen(argv[3], "rb");
    if (!in || !sounds.count) {
        fprintf(stderr, "clean_file: no %s\n", in ? "sounds for that part" : argv[3]);
        return 1;
    }
    fseek(in, 0, SEEK_END);
    const long samples = ftell(in) / (long)(2 * sizeof(float));
    fseek(in, 0, SEEK_SET);
    float *audio = (float *)malloc(sizeof(float) * 2 * (size_t)samples);
    if (!audio || fread(audio, 2 * sizeof(float), (size_t)samples, in) != (size_t)samples)
        return 1;
    fclose(in);
    CleanPlan plan = {.runs = strstr(stages, "runs") != NULL, .runs_lower = strstr(stages, "lower") != NULL || strstr(stages, "seeded") != NULL,
                      .runs_seeded = strstr(stages, "seeded") != NULL,
                      .filter = strstr(stages, "filter") != NULL,
                      .long_sounds = strstr(stages, "long") != NULL, .sounds = &sounds};
    CleanCue *cues = NULL;
    FILE *listed = argc > 7 ? fopen(argv[7], "r") : NULL;
    CleanCue cue;
    while (listed && fscanf(listed, "%lf %7s", &cue.at, cue.name) == 2) {
        cues = (CleanCue *)realloc(cues, sizeof(CleanCue) * (size_t)(plan.cue_count + 1));
        cues[plan.cue_count++] = cue;
    }
    if (listed)
        fclose(listed);
    plan.cues = cues;
    const bool ok = round ? CleanFilter(&plan, audio, samples, rate, NeverStopping) : CleanStretch(&plan, audio, samples, rate, NeverStopping);
    FILE *out = fopen(argv[4], "wb");
    if (!ok || !out || fwrite(audio, 2 * sizeof(float), (size_t)samples, out) != (size_t)samples)
        return 1;
    fclose(out);
    return 0;
}
