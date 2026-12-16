/* Runs the 3DS runtime on a PC, to check it against the PC version and to count its work.
 *
 * usage: run <data dir> <part> <language> <frames> [--hash] [--dump <mm:ss:ff> <file>]... [--stats <file>]
 *
 * --hash prints RtStateHash() at each whole minute of the game's clock, as the console's report
 * does. --dump saves the state the first time the clock reads that. --stats writes a line a frame. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "rt.h"

enum { MAX_DUMPS = 32 };

int main(int argc, char **argv) {
    if (argc < 5) {
        fprintf(stderr, "usage: run <data dir> <part> <language> <frames> [--hash] [--dump mm:ss:ff file] [--stats file]\n");
        return 2;
    }
    struct {
        int clock;
        const char *path;
    } dumps[MAX_DUMPS];
    int dump_count = 0;
    bool hash = false;
    FILE *stats = NULL;
    for (int i = 5; i < argc; i++) {
        if (strcmp(argv[i], "--hash") == 0) {
            hash = true;
        } else if (strcmp(argv[i], "--stats") == 0 && i + 1 < argc) {
            stats = fopen(argv[++i], "w");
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
        fprintf(stats, "frame\tclock\tinstructions\ttraps\tdma\tio\tparked\n");
    clock_t start = clock();
    for (int i = 0; i < frames; i++) {
        RtRunFrame(0);
        const RtStats *s = RtFrameStats();
        int now = RtClockFrames();
        instructions += s->instructions;
        if (stats)
            fprintf(stats, "%d\t%d\t%u\t%u\t%u\t%u\t%u\n", i, now, s->instructions, s->traps, s->dma_bytes, s->io, s->parked);
        if (now == last_clock)
            continue;
        if (hash && now % 3600 == 0)
            printf("%02d:00 %08x frame %d\n", now / 3600, RtStateHash(), i);
        for (int d = 0; d < dump_count; d++) {
            if (dumps[d].clock == now && dumps[d].path) {
                printf("dump %s at frame %d: %s\n", dumps[d].path, i, RtDumpState(dumps[d].path) ? "ok" : "failed");
                dumps[d].path = NULL;
            }
        }
        last_clock = now;
    }
    double seconds = (double)(clock() - start) / CLOCKS_PER_SEC;
    int now = RtClockFrames();
    printf("%d frames in %.2f s (%.0f us a frame), %.0f instructions a frame, clock %02d:%02d.%02d\n", frames, seconds,
           seconds * 1e6 / frames, (double)instructions / frames, now / 3600, now / 60 % 60, now % 60);
    if (stats)
        fclose(stats);
    return 0;
}
