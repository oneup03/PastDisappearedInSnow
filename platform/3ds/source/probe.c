/* Short measurements before the timed run.
 *
 * svcGetSystemTick runs at 268 MHz whatever the CPU's clock, so a loop of known cycles timed
 * against it gives the clock: 268 on an Old 3DS, 804 on a New one with the speed-up on. The
 * load walks show what a cache miss costs, which is most of what decides an Old 3DS's speed
 * (16 KB L1 caches, no L2). A New 3DS's 1 MB walk tells whether its L2 is on.
 */
#include "probe.h"

#include <3ds.h>
#include <stdlib.h>

enum {
    CLOCK_PASSES = 100000,
    /* 64 dependent adds a cycle each, then subs and a predicted branch. */
    CLOCK_CYCLES_A_PASS = 66,
    LINE = 32,
    WALK_LOADS = 400000,
};

static void AddLoop(uint32 passes) {
    uint32 x = 0;
    __asm__ volatile(
        "1:\n"
        ".rept 64\n"
        "add %1, %1, #1\n"
        ".endr\n"
        "subs %0, %0, #1\n"
        "bne 1b\n"
        : "+r"(passes), "+r"(x)
        :
        : "cc");
}

double ProbeClockMhz(void) {
    uint64 best = ~0ull;
    for (int i = 0; i < 3; i++) {
        uint64 start = svcGetSystemTick();
        AddLoop(CLOCK_PASSES);
        uint64 ticks = svcGetSystemTick() - start;
        if (ticks < best)
            best = ticks;
    }
    return (double)CLOCK_PASSES * CLOCK_CYCLES_A_PASS * SYSCLOCK_ARM11 / best / 1e6;
}

/* One pointer a cache line, the lines in one random cycle (Sattolo's shuffle), so each load
 * depends on the last and no line is read twice a lap. */
double ProbeLoadWalk(uint32 bytes) {
    uint32 lines = bytes / LINE;
    uint8 *memory = aligned_alloc(LINE, bytes);
    uint32 *order = malloc(lines * sizeof *order);
    if (!memory || !order) {
        free(memory);
        free(order);
        return 0;
    }
    uint32 seed = 0x9E3779B9u;
    for (uint32 i = 0; i < lines; i++)
        order[i] = i;
    for (uint32 i = lines - 1; i > 0; i--) {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        uint32 j = seed % i;
        uint32 t = order[i];
        order[i] = order[j];
        order[j] = t;
    }
    for (uint32 i = 0; i < lines; i++)
        *(void **)(memory + order[i] * LINE) = memory + order[(i + 1) % lines] * LINE;

    void *volatile sink;
    void **p = (void **)memory;
    for (uint32 i = 0; i < lines; i++)  /* one lap first, so 8 KB starts in the cache */
        p = (void **)*p;
    uint64 start = svcGetSystemTick();
    for (uint32 i = 0; i < WALK_LOADS; i++)
        p = (void **)*p;
    uint64 ticks = svcGetSystemTick() - start;
    sink = p;
    (void)sink;
    free(order);
    free(memory);
    return (double)ticks * 1e9 / SYSCLOCK_ARM11 / WALK_LOADS;
}

const char *ProbeModel(void) {
    static const char *const names[] = {"Old 3DS", "Old 3DS XL", "New 3DS", "Old 2DS", "New 3DS XL",
                                        "New 2DS XL"};
    uint8 model = 0xFF;
    if (R_SUCCEEDED(cfguInit())) {
        if (R_FAILED(CFGU_GetSystemModel(&model)))
            model = 0xFF;
        cfguExit();
    }
    return model < sizeof names / sizeof names[0] ? names[model] : "unknown model";
}

bool ProbeEmulator(void) {
    s64 id = 0;
    return R_SUCCEEDED(svcGetSystemInfo(&id, 0x20000, 0)) && id != 0;
}

int ProbeLuma(void) {
    s64 version = 0;
    if (R_FAILED(svcGetSystemInfo(&version, 0x10000, 0)))
        return 0;
    return (int)GET_VERSION_MAJOR((uint32)version) * 100 + (int)GET_VERSION_MINOR((uint32)version);
}
