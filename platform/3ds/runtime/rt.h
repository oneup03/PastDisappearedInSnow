#pragma once
#include "types.h"

/* The console, as far as this game needs one: see rt.c. Portable, so that the same code runs on
 * a PC for checking. Standard C only: no libctru in here or in anything it includes. */
enum { RT_ROM_SIZE = 0x100000, RT_RAM_SIZE = 0x20000, RT_SRAM_SIZE = 0x8000 };

/* What one frame did, for the speed test. */
typedef struct RtStats {
    uint32 instructions;  /* 65816 instructions run */
    uint32 traps;         /* replaced routines called */
    uint32 dma_bytes;
    uint32 io;            /* register reads and writes */
    uint32 parked;        /* master clocks skipped in the frame wait, of 346888 a frame */
} RtStats;

/* Folder with images/, translation/ and assets/ in it, no trailing slash. Call first. */
void RtSetDataDir(const char *dir);

/* Load a part ("zen", "chu", "kou") from <data>/images/<part>.sfc, apply the language ("en",
 * "zh-Hans" or "ja") and reset the console. False, with why in *error, if it can't. */
bool RtLoadPart(const char *part, const char *language, const char **error);

/* One picture's worth of the game. pad is the Super Famicom pad: B Y Select Start Up Down Left
 * Right A X L R from bit 15 down to bit 4. */
void RtRunFrame(uint16 pad);

const RtStats *RtFrameStats(void);

/* The game's broadcast clock, in frames: (minute * 60 + second) * 60 + frame. */
int RtClockFrames(void);

/* CRC-32 of work RAM, video RAM, palette and sprites together, to show that a run on the
 * console and one on a PC did the same. */
uint32 RtStateHash(void);

/* Work RAM, then VRAM (64 KB), CGRAM (512) and OAM (544), as one file. */
bool RtDumpState(const char *path);
