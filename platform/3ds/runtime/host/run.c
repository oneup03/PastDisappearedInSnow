/* Runs the 3DS runtime on a PC, to check it against the PC version and to count its work.
 *
 * usage: run <data dir> <part> <language> <frames> [--hash] [--dump <mm:ss:ff> <file>]... [--stats <file>]
 *            [--picture <dir>] [--press <seed>] [--looks <file>]
 *            [--sound <file>] [--states <frames>] [--start <frame>]...
 *
 * --hash prints RtStateHash() at each whole minute of the game's clock. --dump saves the state the
 * first time the clock reads that, or the picture if the file is a .ppm. --stats writes a line a
 * frame. --picture checks every frame's picture (check_picture.h) and saves the wrong ones there.
 * --press presses buttons at random, to get to what no input never shows. --looks writes a line for
 * each frame that looks different from the last: compare two builds' to see if they draw the same.
 * --sound writes what's heard (host_sound.h). --states saves the machine every so many frames, loads
 * the part afresh and then the state, and sees that it goes on as it did without. --start presses
 * START for four frames from that frame: twice in the player's turn moves on (src/pacing.c). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "check_picture.h"
#include "host_sound.h"
#include "picture.h"
#include "rt.h"

enum { MAX_DUMPS = 96, MAX_STARTS = 16, START_FRAMES = 4, PAD_START = 0x1000 };

/* A button held for a few frames now and then: mostly A, the pad's directions and B. */
static uint16 RandomPad(uint32 *seed) {
    static const uint16 kButtons[16] = {0x0080, 0x0080, 0x0080, 0x0080, 0x0080, 0x8000, 0x8000, 0x0800,
                                        0x0800, 0x0400, 0x0400, 0x0200, 0x0100, 0x1000, 0x2000, 0x0020};
    static int left;
    static uint16 held;
    if (left-- <= 0) {
        *seed = *seed * 1664525u + 1013904223u;
        held = held ? 0 : kButtons[*seed >> 28];
        left = held ? 2 + (int)(*seed >> 20 & 7) : 4 + (int)(*seed >> 16 & 63);
    }
    return held;
}

static void Look(FILE *f, int frame) {
    static uint32 pixels[PIC_WIDTH * PIC_HEIGHT], last;
    PictureDraw(pixels);
    uint32 hash = 2166136261u;
    for (int i = 0; i < PIC_WIDTH * PIC_HEIGHT; i++)
        hash = (hash ^ pixels[i]) * 16777619u;
    if (hash != last) {
        int clock = RtClockFrames();
        fprintf(f, "%d\t%02d:%02d.%02d\t%08x\n", frame, clock / 3600, clock / 60 % 60, clock % 60, hash);
    }
    last = hash;
}

/* From now: some frames, then the same again from a saved state. Leaves the machine as they end. */
static bool CheckState(const char *part, const char *language, uint32 *seed) {
    enum { FRAMES = 60 };
    uint16 pads[FRAMES];
    uint32 hashes[FRAMES];
    const size_t size = RtStateSize();
    const char *error;
    void *state = malloc(size);
    RtSaveState(state);
    for (int i = 0; i < FRAMES; i++) {
        pads[i] = *seed ? RandomPad(seed) : 0;
        RtRunFrame(pads[i]);
        hashes[i] = RtStateHash();
    }
    bool good = RtLoadPart(part, language, &error) && RtLoadState(state, size);
    for (int i = 0; i < FRAMES && good; i++) {
        RtRunFrame(pads[i]);
        if (RtStateHash() != hashes[i]) {
            int clock = RtClockFrames();
            printf("state: not the same %d frames on, clock %02d:%02d.%02d\n", i + 1, clock / 3600, clock / 60 % 60, clock % 60);
            good = false;
        }
    }
    free(state);
    return good;
}

static bool Dump(const char *path) {
    static uint32 pixels[PIC_WIDTH * PIC_HEIGHT];
    size_t length = strlen(path);
    if (length < 4 || strcmp(path + length - 4, ".ppm") != 0)
        return RtDumpState(path);
    PictureDraw(pixels);
    SavePicture(path, (const uint32 *const[]){pixels}, 1);
    return true;
}

int main(int argc, char **argv) {
    if (argc < 5) {
        fprintf(stderr, "usage: run <data dir> <part> <language> <frames> [--hash] [--dump mm:ss:ff file] [--stats file] "
                        "[--picture dir] [--press seed] [--looks file] [--sound file] [--states frames] [--start frame]...\n");
        return 2;
    }
    struct {
        int clock;
        const char *path;
    } dumps[MAX_DUMPS];
    int dump_count = 0;
    bool hash = false;
    FILE *stats = NULL, *looks = NULL;
    const char *picture_dir = NULL;
    bool sound = false;
    int states = 0, states_checked = 0, states_wrong = 0;
    uint32 seed = 0;
    int starts[MAX_STARTS], start_count = 0;
    for (int i = 5; i < argc; i++) {
        if (strcmp(argv[i], "--hash") == 0) {
            hash = true;
        } else if (strcmp(argv[i], "--stats") == 0 && i + 1 < argc) {
            stats = fopen(argv[++i], "w");
        } else if (strcmp(argv[i], "--picture") == 0 && i + 1 < argc) {
            picture_dir = argv[++i];
        } else if (strcmp(argv[i], "--looks") == 0 && i + 1 < argc) {
            looks = fopen(argv[++i], "w");
        } else if (strcmp(argv[i], "--sound") == 0 && i + 1 < argc) {
            sound = HostSoundOpen(argv[++i]);
        } else if (strcmp(argv[i], "--states") == 0 && i + 1 < argc) {
            states = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--start") == 0 && i + 1 < argc && start_count < MAX_STARTS) {
            starts[start_count++] = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--press") == 0 && i + 1 < argc) {
            seed = (uint32)strtoul(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--dump") == 0 && i + 2 < argc && dump_count < MAX_DUMPS) {
            int m, s, f;
            if (sscanf(argv[++i], "%d:%d:%d", &m, &s, &f) != 3)
                return 2;
            dumps[dump_count].clock = (m * 60 + s) * 60 + f;
            dumps[dump_count++].path = argv[++i];
        }
    }
    const char *error;
    RtSetDataDir(argv[1]);
    if (!RtLoadPart(argv[2], argv[3], &error)) {
        fprintf(stderr, "%s\n", error);
        return 1;
    }
    int frames = atoi(argv[4]), last_clock = -1;
    uint64 instructions = 0;
    if (stats)
        fprintf(stats, "frame\tclock\tinstructions\ttraps\tdma\tio\tparked\tus\n");
    clock_t start = clock();
    for (int i = 0; i < frames; i++) {
        struct timespec before, after;
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &before);
        uint16 pad = seed ? RandomPad(&seed) : 0;
        for (int s = 0; s < start_count; s++)
            if (i >= starts[s] && i < starts[s] + START_FRAMES)
                pad = PAD_START;
        RtRunFrame(pad);
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &after);
        if (picture_dir)
            CheckPicture(picture_dir, i);
        if (looks)
            Look(looks, i);
        if (sound)
            HostSoundFrame();
        if (states && i % states == states - 1) {
            states_checked++;
            states_wrong += !CheckState(argv[2], argv[3], &seed);
        }
        const RtStats *s = RtFrameStats();
        int now = RtClockFrames();
        instructions += s->instructions;
        if (stats)
            fprintf(stats, "%d\t%d\t%u\t%u\t%u\t%u\t%u\t%.1f\n", i, now, s->instructions, s->traps, s->dma_bytes, s->io, s->parked,
                    (double)(after.tv_sec - before.tv_sec) * 1e6 + (double)(after.tv_nsec - before.tv_nsec) / 1e3);
        if (now == last_clock)
            continue;
        if (hash && now % 3600 == 0)
            printf("%02d:00 %08x frame %d\n", now / 3600, RtStateHash(), i);
        for (int d = 0; d < dump_count; d++) {
            if (dumps[d].clock == now && dumps[d].path) {
                printf("dump %s at frame %d: %s\n", dumps[d].path, i, Dump(dumps[d].path) ? "ok" : "failed");
                dumps[d].path = NULL;
            }
        }
        last_clock = now;
    }
    double seconds = (double)(clock() - start) / CLOCKS_PER_SEC;
    int now = RtClockFrames();
    printf("%d frames in %.2f s (%.0f us a frame), %.0f instructions a frame, clock %02d:%02d.%02d\n", frames, seconds,
           seconds * 1e6 / frames, (double)instructions / frames, now / 3600, now / 60 % 60, now % 60);
    if (states)
        printf("states: %d checked, %d wrong, %u bytes each\n", states_checked, states_wrong, (unsigned)RtStateSize());
    if (stats)
        fclose(stats);
    if (looks)
        fclose(looks);
    if (sound)
        HostSoundClose();
    if (picture_dir) {
        const PictureTotals *t = PictureCheckTotals();
        printf("pictures: %d frames, %d distinct; wrong: CPU %d, GPU %d (worst %d); %d sent to the CPU\n", t->frames,
               t->distinct, t->draw_wrong, t->build_wrong, t->worst_difference, t->sent_to_cpu);
        printf("at most %d rectangles, %d draws, %d tiles; %.1f tiles a distinct frame\n", t->max_rects, t->max_draws,
               t->max_tiles, (double)t->tiles / (t->distinct ? t->distinct : 1));
        return t->draw_wrong || t->build_wrong;
    }
    return 0;
}
