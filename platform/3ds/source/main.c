/* The 3DS speed test.
 *
 * Runs the game's opening from a cold start, frames back to back with no pacing, no picture
 * and no sound, and times each RtRunFrame. The game is the player's own image on the SD card;
 * nothing of it is in this program. Results go to the screen and to speedtest.txt and
 * speedtest.bin beside it.
 *
 * Held at launch: R turns on a New 3DS's 804 MHz and L2 (off by default, so a New 3DS times
 * as an Old one); L adds the CPU's counters to each frame (Luma3DS 8 or later).
 */
#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "buildinfo.h"
#include "pmu.h"
#include "probe.h"
#include "report.h"
#include "rt.h"

#define DATA_DIR "sdmc:/3ds/PastVanishedSnow"

/* The main thread's stack for a .3dsx; the CIA's is StackSize in its RSF. */
u32 __stacksize__ = 512 * 1024;

enum {
    MAX_FRAMES = 30000,
    PROGRESS_EVERY = 120,
    MINUTE = 60 * 60,
    /* The clock starts at 59:59 of the hour before; the opening is 0:00 to here. */
    END_CLOCK = (6 * 60 + 45) * 60,
    /* aptMainLoop taking longer than this was HOME or sleep. */
    SUSPENDED_MS = 100,
};

static void WaitForStart(void) {
    while (aptMainLoop()) {
        hidScanInput();
        if (hidKeysDown() & KEY_START)
            break;
        gfxFlushBuffers();
        gfxSwapBuffers();
        gspWaitForVBlank();
    }
}

static double Seconds(uint64 ticks) {
    return (double)ticks / SYSCLOCK_ARM11;
}

static void Probes(Run *run) {
    double mhz = ProbeClockMhz();
    run->cpu_mhz = mhz > 500 ? 804 : 268;
    double walk_8k = ProbeLoadWalk(8 * 1024);
    double walk_128k = ProbeLoadWalk(128 * 1024);
    double walk_1m = ProbeLoadWalk(1024 * 1024);
    bool is_new = false;
    APT_CheckNew3DS(&is_new);
    Say("Clock about %.0f MHz (64 adds a pass)\n", mhz);
    Say("Load walks: 8 KB %.1f ns, 128 KB %.1f ns, 1 MB %.1f ns\n", walk_8k, walk_128k, walk_1m);
    /* A New 3DS's L2 serves 1 MB in about 36 ns; without it a load takes about 215. */
    Say("L2 cache: %s\n", !is_new ? "none (Old 3DS)" : walk_1m < 100 ? "on" : "off");
}

static bool RunFrames(Run *run, bool pmu) {
    /* The clock reads 0 while the game starts, then 59:59 of the hour before, then 0:00. */
    bool seen_last_hour = false, seen_hour = false;
    int next_minute = 0;
    uint64 start = svcGetSystemTick();
    printf("\n");
    while (run->frames < run->capacity) {
        uint32 before[3], after[3];
        if (pmu)
            PmuSelect(run->frames & 1, before);
        uint64 t0 = svcGetSystemTick();
        RtRunFrame(0);
        uint64 t1 = svcGetSystemTick();
        if (pmu) {
            PmuRead(after);
            PmuRecord *p = &run->pmu[run->frames];
            p->cycles = after[0] - before[0];
            p->event0 = after[1] - before[1];
            p->event1 = after[2] - before[2];
        }

        /* Everything from here on is outside the frame's time. */
        int clock = RtClockFrames();
        RunAddFrame(run, t1 - t0, RtFrameStats(), clock);
        if (clock >= 59 * MINUTE)
            seen_last_hour = true;
        if (seen_last_hour && clock < MINUTE)
            seen_hour = true;
        while (seen_hour && next_minute < MAX_HASHES && clock >= next_minute * MINUTE)
            RunAddHash(run, next_minute++, clock, RtStateHash());
        if (seen_hour && clock >= END_CLOCK)
            break;

        if (run->frames % PROGRESS_EVERY == 0) {
            const FrameRecord *last = &run->records[run->frames - 1];
            printf("\rframe %5d  clock %d:%02d  %5.2f ms ", run->frames, clock / MINUTE,
                   clock / 60 % 60, last->us / 1000.0);
            gfxFlushBuffers();
            uint64 apt_start = svcGetSystemTick();
            if (!aptMainLoop()) {
                run->stopped = true;
                run->seconds = Seconds(svcGetSystemTick() - start);
                return false;
            }
            if (Seconds(svcGetSystemTick() - apt_start) * 1000 > SUSPENDED_MS)
                run->suspensions++;
            hidScanInput();
            /* (held too: this looks only every 120 frames, seconds apart on a console) */
            if ((hidKeysDown() | hidKeysHeld()) & KEY_START) {
                run->stopped = true;
                break;
            }
        }
    }
    run->seconds = Seconds(svcGetSystemTick() - start);
    printf("\n");
    return true;
}

/* A run with the CPU's counters has files of its own, so that it can follow a plain one. */
static void ResultPath(char *out, size_t size, bool counters, const char *extension) {
    snprintf(out, size, "%s/speedtest%s%s%s.%s", DATA_DIR, PVS_BUILD_TAG[0] ? "-" : "", PVS_BUILD_TAG,
             counters ? "-counters" : "", extension);
}

int main(void) {
    gfxInitDefault();
    consoleInit(GFX_TOP, NULL);
    consoleDebugInit(debugDevice_SVC);
    gspWaitForVBlank();
    hidScanInput();
    uint32 held = hidKeysHeld();
    bool speedup = held & KEY_R;
    bool want_pmu = held & KEY_L;
    if (speedup)
        osSetSpeedupEnable(true);

    static Run run;
    run.speedup = speedup;
    char text_path[128], records_path[128];
    ResultPath(text_path, sizeof text_path, want_pmu, "txt");
    ResultPath(records_path, sizeof records_path, want_pmu, "bin");

    Say("PastVanishedSnow 3DS speed test%s%s\n", PVS_BUILD_TAG[0] ? ", build " : "", PVS_BUILD_TAG);
    Say("Commit %s, gcc %s\n", PVS_BUILD_COMMIT, PVS_BUILD_GCC);
    Say("Flags %s\n", PVS_BUILD_FLAGS);
    bool emulator = ProbeEmulator();
    int luma = ProbeLuma();
    Say("%s%s, Luma3DS %s", ProbeModel(), emulator ? " (an emulator)" : "", luma ? "" : "none\n");
    if (luma)
        Say("%d.%d\n", luma / 100, luma % 100);
    Say("New 3DS speed-up %s\n", speedup ? "asked for (R held)" : "not asked for");
    Say("Heap %lu KB, linear heap %lu KB\n", (unsigned long)(envGetHeapSize() / 1024),
        (unsigned long)(envGetLinearHeapSize() / 1024));
    Probes(&run);

    const char *why = NULL;
    run.pmu_available = !emulator && luma >= 800;
    bool pmu = false;
    if (want_pmu) {
        pmu = PmuStart(&why);
        Say("CPU counters: %s%s\n", pmu ? "on, two events each frame in turn" : "off, ",
            pmu ? "" : why);
    }

    RtSetDataDir(DATA_DIR);
    const char *error = "unknown";
    uint64 load_start = svcGetSystemTick();
    if (!RtLoadPart("zen", "en", &error)) {
        Say("\nCan't load the game:\n%s\n\nExpected %s/images/zen.sfc, made by the PC version "
            "(see README.txt).\n\nSTART: quit\n", error, DATA_DIR);
        WriteReportWith(text_path, "");
        WaitForStart();
        goto out;
    }
    Say("Loaded images/zen.sfc in %.0f ms\n", Seconds(svcGetSystemTick() - load_start) * 1000);

    run.capacity = MAX_FRAMES;
    run.records = calloc(MAX_FRAMES, sizeof *run.records);
    run.pmu = pmu ? calloc(MAX_FRAMES, sizeof *run.pmu) : NULL;
    if (!run.records || (pmu && !run.pmu)) {
        Say("Out of memory for the records.\nSTART: quit\n");
        WaitForStart();
        goto out;
    }
    /* Written now so that a run that never ends still leaves the above. */
    WriteReportWith(text_path, "(Running: if the file ends here, the run didn't finish.)\n");
    Say("Running the opening to 6:45, START stops\n");

    /* Closed from the HOME Menu: still save what there is, then go. */
    bool closing = !RunFrames(&run, pmu);
    PmuStop();
    Report(&run);
    bool saved = WriteReportWith(text_path, "") && WriteRecords(records_path, &run);
    Say("%s %s\n", saved ? "Saved" : "Couldn't save", text_path);
    fprintf(stderr, "speedtest: report written\n");
    if (closing)
        goto out;
    Say("START: quit\n");
    WaitForStart();

out:
    PmuStop();
    if (speedup)
        osSetSpeedupEnable(false);
    free(run.records);
    free(run.pmu);
    gfxExit();
    return 0;
}
