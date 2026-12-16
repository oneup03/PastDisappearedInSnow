#pragma once
#include "rt.h"

/* The speed test's records and what is made of them: see report.c. */

enum {
    SLOW_COUNT = 20,
    MAX_SPANS = 64,      /* span 0: before the clock rolls to 0:00; then 15 s each */
    MAX_HASHES = 16,
    SPAN_FRAMES = 15 * 60,
};

/* One frame, as kept while timing and as written to speedtest.bin (little-endian). */
typedef struct FrameRecord {
    uint16 us;            /* RtRunFrame's time in microseconds, 65535 if longer */
    uint16 instructions;  /* RtFrameStats()->instructions, 65535 if more */
    int32 clock;          /* RtClockFrames() after the frame */
} FrameRecord;

/* The CPU's counters over one frame (hold L at launch): cycles, then the pair's two events.
 * Even frames count I-cache misses and D-cache read misses, odd frames ARM instructions and
 * D-cache write misses. */
typedef struct PmuRecord {
    uint32 cycles, event0, event1;
} PmuRecord;

typedef struct SlowFrame {
    int frame, clock;
    uint32 us;
    RtStats stats;
} SlowFrame;

typedef struct MinuteHash {
    int minute, frame, clock;
    uint32 hash;
} MinuteHash;

typedef struct SpanSums {
    uint64 traps, dma_bytes, io, parked;
} SpanSums;

typedef struct Run {
    FrameRecord *records;
    PmuRecord *pmu;  /* NULL unless the counters are on */
    int frames, capacity;
    SlowFrame slow[SLOW_COUNT];
    int slow_count;
    MinuteHash hashes[MAX_HASHES];
    int hash_count;
    SpanSums sums[MAX_SPANS];
    int cpu_mhz;           /* what the clock probe found: 268 or 804 */
    double seconds;        /* the whole run, wall clock, progress lines included */
    int suspensions;       /* times HOME or sleep held the run */
    bool stopped;          /* START, or closed from HOME, before the end */
    bool speedup;          /* the New 3DS's clock asked for (R at launch) */
    bool pmu_available;
} Run;

/* Text for the report: to the screen, stderr and the file (Say), or the file only (File). */
void Say(const char *format, ...) __attribute__((format(printf, 1, 2)));
void File(const char *format, ...) __attribute__((format(printf, 1, 2)));

int SpanOf(int clock);
void RunAddFrame(Run *run, uint64 ticks, const RtStats *stats, int clock);
void RunAddHash(Run *run, int minute, int clock, uint32 hash);

/* Writes the tables and the verdict into the report text. */
void Report(const Run *run);
/* The report so far, then note. */
bool WriteReportWith(const char *path, const char *note);
bool WriteRecords(const char *path, const Run *run);
