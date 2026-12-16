/* The speed test's report: what the frames cost, overall and per 15 s of the game's clock.
 *
 * Nothing here runs inside a frame's timing. RunAddFrame runs between frames; the rest after
 * the run. The text goes to speedtest.txt, and the lines worth seeing at once to the screen
 * too. The bar is a 95th percentile under 8 ms.
 */
#include "report.h"

#include <3ds.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    TEXT_SIZE = 96 * 1024,
    BAR_US = 8000,
    HOUR_HALF = 30 * 60 * 60,  /* a clock past this is the hour before 0:00 */
};

static char g_text[TEXT_SIZE];
static size_t g_length;

static void Append(const char *format, va_list args) {
    if (g_length >= TEXT_SIZE - 1)
        return;
    int n = vsnprintf(g_text + g_length, TEXT_SIZE - g_length, format, args);
    if (n > 0)
        g_length += (size_t)n < TEXT_SIZE - g_length ? (size_t)n : TEXT_SIZE - 1 - g_length;
}

void Say(const char *format, ...) {
    va_list args;
    va_start(args, format);
    Append(format, args);
    va_end(args);
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
    gfxFlushBuffers();
}

void File(const char *format, ...) {
    va_list args;
    va_start(args, format);
    Append(format, args);
    va_end(args);
}

int SpanOf(int clock) {
    if (clock >= HOUR_HALF)
        return 0;
    int span = 1 + clock / SPAN_FRAMES;
    return span < MAX_SPANS ? span : MAX_SPANS - 1;
}

static uint32 TicksToUs(uint64 ticks) {
    return (uint32)(ticks * 1000000u / SYSCLOCK_ARM11);
}

void RunAddFrame(Run *run, uint64 ticks, const RtStats *stats, int clock) {
    uint32 us = TicksToUs(ticks);
    FrameRecord *record = &run->records[run->frames];
    record->us = us > 0xFFFF ? 0xFFFF : (uint16)us;
    record->instructions = stats->instructions > 0xFFFF ? 0xFFFF : (uint16)stats->instructions;
    record->clock = clock;

    SpanSums *sums = &run->sums[SpanOf(clock)];
    sums->traps += stats->traps;
    sums->dma_bytes += stats->dma_bytes;
    sums->io += stats->io;
    sums->parked += stats->parked;

    /* The slowest frames, kept sorted, slowest first. */
    int at = run->slow_count;
    if (at == SLOW_COUNT) {
        if (us <= run->slow[SLOW_COUNT - 1].us) {
            run->frames++;
            return;
        }
        at--;
    } else {
        run->slow_count++;
    }
    while (at > 0 && run->slow[at - 1].us < us) {
        run->slow[at] = run->slow[at - 1];
        at--;
    }
    run->slow[at] = (SlowFrame){.frame = run->frames, .clock = clock, .us = us, .stats = *stats};
    run->frames++;
}

void RunAddHash(Run *run, int minute, int clock, uint32 hash) {
    if (run->hash_count < MAX_HASHES)
        run->hashes[run->hash_count++] = (MinuteHash){minute, run->frames - 1, clock, hash};
}

static void ClockText(char *out, size_t size, int clock) {
    snprintf(out, size, "%d:%02d.%02d", clock / 3600, clock / 60 % 60, clock % 60);
}

static void SpanText(char *out, size_t size, int span) {
    if (span == 0) {
        snprintf(out, size, "59:59-0:00");
        return;
    }
    int from = (span - 1) * 15, to = from + 15;
    snprintf(out, size, "%d:%02d-%d:%02d", from / 60, from % 60, to / 60, to % 60);
}

static int CompareU16(const void *a, const void *b) {
    return (int)*(const uint16 *)a - (int)*(const uint16 *)b;
}

typedef struct Stats {
    int frames;
    double mean_us, mean_instructions;
    uint32 p50, p95, p99, max;
    int over8, over12, over16;
} Stats;

/* Nearest rank, on values already sorted. */
static uint32 Percentile(const uint16 *sorted, int n, int percent) {
    int rank = (n * percent + 99) / 100;
    return sorted[rank > 0 ? rank - 1 : 0];
}

/* Frames whose span is wanted (or all, with span -1). scratch holds capacity values. */
static Stats Measure(const Run *run, int span, uint16 *scratch) {
    Stats s = {0};
    uint64 us = 0, instructions = 0;
    for (int i = 0; i < run->frames; i++) {
        const FrameRecord *r = &run->records[i];
        if (span >= 0 && SpanOf(r->clock) != span)
            continue;
        scratch[s.frames++] = r->us;
        us += r->us;
        instructions += r->instructions;
        s.over8 += r->us > 8000;
        s.over12 += r->us > 12000;
        s.over16 += r->us > 16700;
    }
    if (!s.frames)
        return s;
    qsort(scratch, (size_t)s.frames, sizeof *scratch, CompareU16);
    s.mean_us = (double)us / s.frames;
    s.mean_instructions = (double)instructions / s.frames;
    s.p50 = Percentile(scratch, s.frames, 50);
    s.p95 = Percentile(scratch, s.frames, 95);
    s.p99 = Percentile(scratch, s.frames, 99);
    s.max = scratch[s.frames - 1];
    return s;
}

/* Host cycles per 65816 instruction: the mean time at the CPU's clock over the mean count. */
static double Cpi(const Stats *s, int mhz) {
    return s->mean_instructions > 0 ? s->mean_us * mhz / s->mean_instructions : 0;
}

static void StatsRow(const char *label, const Stats *s, int mhz) {
    File("%-11s %6d %6.2f %6.2f %6.2f %6.2f %6.2f %7.0f %6.1f %5d %5d %5d\n", label, s->frames,
         s->mean_us / 1000, s->p50 / 1000.0, s->p95 / 1000.0, s->p99 / 1000.0, s->max / 1000.0,
         s->mean_instructions, Cpi(s, mhz), s->over8, s->over12, s->over16);
}

static void PmuTable(const Run *run) {
    File("\nCPU counters, core 0 (everything it ran, the readings too), a frame:\n");
    File("%-11s %8s %8s %8s %8s %8s %6s\n", "span", "Mcycles", "ARM ins", "I-miss", "D-rmiss",
         "D-wmiss", "CPI");
    for (int span = -1; span < MAX_SPANS; span++) {
        double sum[2][3] = {{0}}, cycles[2] = {0};
        int n[2] = {0};
        for (int i = 0; i < run->frames; i++) {
            if (span >= 0 && SpanOf(run->records[i].clock) != span)
                continue;
            const PmuRecord *p = &run->pmu[i];
            int pair = i & 1;
            n[pair]++;
            cycles[pair] += p->cycles;
            sum[pair][0] += p->event0;
            sum[pair][1] += p->event1;
        }
        if (!n[0] || !n[1])
            continue;
        char label[24];
        if (span < 0)
            snprintf(label, sizeof label, "all");
        else
            SpanText(label, sizeof label, span);
        double all_cycles = (cycles[0] + cycles[1]) / (n[0] + n[1]);
        double instructions = sum[1][0] / n[1];
        File("%-11s %8.3f %8.0f %8.0f %8.0f %8.0f %6.2f\n", label, all_cycles / 1e6, instructions,
             sum[0][0] / n[0], sum[0][1] / n[0], sum[1][1] / n[1],
             instructions > 0 ? cycles[1] / n[1] / instructions : 0);
    }
}

void Report(const Run *run) {
    uint16 *scratch = malloc((size_t)(run->frames ? run->frames : 1) * sizeof *scratch);
    if (!scratch) {
        Say("Out of memory for the report.\n");
        return;
    }
    Stats all = Measure(run, -1, scratch);
    int mhz = run->cpu_mhz;

    File("\n");
    Say("%d frames in %.1f s%s%s\n", run->frames, run->seconds, run->stopped ? ", stopped early" : "",
        run->suspensions ? ", held by HOME or sleep" : "");
    if (!all.frames) {
        free(scratch);
        return;
    }
    Say("ms: mean %.2f p50 %.2f p95 %.2f p99 %.2f max %.2f\n", all.mean_us / 1000, all.p50 / 1000.0,
        all.p95 / 1000.0, all.p99 / 1000.0, all.max / 1000.0);
    Say("over 8 ms %d, over 12 ms %d, over 16.7 ms %d\n", all.over8, all.over12, all.over16);
    Say("65816 instructions %.0f a frame, %.1f cycles each at %d MHz\n", all.mean_instructions,
        Cpi(&all, mhz), mhz);

    File("\nPer 15 s of the game's clock (ms; instructions are the 65816's; CPI is host cycles per "
         "one at %d MHz):\n", mhz);
    File("%-11s %6s %6s %6s %6s %6s %6s %7s %6s %5s %5s %5s\n", "span", "frames", "mean", "p50",
         "p95", "p99", "max", "instr", "CPI", ">8", ">12", ">16.7");
    StatsRow("all", &all, mhz);
    int worst_span = -1;
    uint32 worst_p95 = 0;
    for (int span = 0; span < MAX_SPANS; span++) {
        Stats s = Measure(run, span, scratch);
        if (!s.frames)
            continue;
        char label[24];
        SpanText(label, sizeof label, span);
        StatsRow(label, &s, mhz);
        if (span > 0 && s.p95 > worst_p95) {
            worst_p95 = s.p95;
            worst_span = span;
        }
    }

    File("\nPer 15 s, means a frame: traps, DMA bytes, register reads and writes, master clocks "
         "parked (of 346888):\n");
    for (int span = 0; span < MAX_SPANS; span++) {
        int n = 0;
        for (int i = 0; i < run->frames; i++)
            n += SpanOf(run->records[i].clock) == span;
        if (!n)
            continue;
        char label[24];
        SpanText(label, sizeof label, span);
        const SpanSums *s = &run->sums[span];
        File("%-11s %8.1f %8.1f %8.1f %9.0f\n", label, (double)s->traps / n, (double)s->dma_bytes / n,
             (double)s->io / n, (double)s->parked / n);
    }

    File("\nThe %d slowest frames:\n", run->slow_count);
    File("%6s %9s %7s %6s %6s %6s %6s %7s\n", "frame", "clock", "ms", "instr", "traps", "dma", "io",
         "parked");
    for (int i = 0; i < run->slow_count; i++) {
        const SlowFrame *f = &run->slow[i];
        char clock[24];
        ClockText(clock, sizeof clock, f->clock);
        File("%6d %9s %7.3f %6lu %6lu %6lu %6lu %7lu\n", f->frame, clock, f->us / 1000.0,
             (unsigned long)f->stats.instructions, (unsigned long)f->stats.traps,
             (unsigned long)f->stats.dma_bytes, (unsigned long)f->stats.io,
             (unsigned long)f->stats.parked);
    }

    File("\nRtStateHash at each whole minute (the first frame at or past it):\n");
    for (int i = 0; i < run->hash_count; i++) {
        const MinuteHash *h = &run->hashes[i];
        char clock[24];
        ClockText(clock, sizeof clock, h->clock);
        File("minute %d  frame %6d  clock %9s  hash %08lx\n", h->minute, h->frame, clock,
             (unsigned long)h->hash);
    }

    if (run->pmu)
        PmuTable(run);
    else if (run->pmu_available)
        File("\n(CPU counters: hold L at launch.)\n");

    if (worst_span > 0) {
        char label[24];
        SpanText(label, sizeof label, worst_span);
        Say("Worst span %s: p95 %.2f ms\n", label, worst_p95 / 1000.0);
    }
    if (all.p95 < BAR_US)
        Say("Verdict: PASS, p95 %.2f ms is under 8 ms\n", all.p95 / 1000.0);
    else
        Say("Verdict: FAIL, p95 %.2f ms is not under 8 ms\n", all.p95 / 1000.0);
    if (run->stopped)
        Say("(The run was stopped early: it doesn't cover the opening.)\n");
    free(scratch);
}

static bool WriteAll(const char *path, const void *a, size_t a_size, const void *b, size_t b_size,
                     const void *c, size_t c_size) {
    FILE *f = fopen(path, "wb");
    if (!f)
        return false;
    bool ok = fwrite(a, 1, a_size, f) == a_size && fwrite(b, 1, b_size, f) == b_size &&
              fwrite(c, 1, c_size, f) == c_size;
    return fclose(f) == 0 && ok;
}

bool WriteReportWith(const char *path, const char *note) {
    return WriteAll(path, g_text, g_length, note, strlen(note), "", 0);
}

/* speedtest.bin: this header, then run->frames FrameRecords (8 bytes each), then, if flags
 * bit 1 is set, as many PmuRecords (12 bytes each; pairs as in report.h). Little-endian. */
typedef struct RecordsHeader {
    char magic[4];       /* "PVST" */
    uint32 version;      /* 1 */
    uint32 frames;
    uint32 record_size;  /* sizeof(FrameRecord) */
    uint32 tick_hz;      /* svcGetSystemTick's rate */
    uint32 cpu_mhz;
    uint32 flags;        /* bit 0 New 3DS speed-up on, bit 1 CPU counters follow */
    uint32 reserved;
} RecordsHeader;

bool WriteRecords(const char *path, const Run *run) {
    RecordsHeader header = {
        .magic = {'P', 'V', 'S', 'T'},
        .version = 1,
        .frames = (uint32)run->frames,
        .record_size = sizeof(FrameRecord),
        .tick_hz = SYSCLOCK_ARM11,
        .cpu_mhz = (uint32)run->cpu_mhz,
        .flags = (run->speedup ? 1u : 0u) | (run->pmu ? 2u : 0u),
    };
    return WriteAll(path, &header, sizeof header, run->records, (size_t)run->frames * sizeof(FrameRecord),
                    run->pmu ? (const void *)run->pmu : "", run->pmu ? (size_t)run->frames * sizeof(PmuRecord) : 0);
}
