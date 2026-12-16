#pragma once
#include "rt.h"

/* The ARM11's own counters, per frame: see pmu.c. */

/* Turns the counters on. False, with why in *why, in an emulator, without Luma3DS 8 or later,
 * or if the call didn't reach them. */
bool PmuStart(const char **why);

/* Choose the pair of events (0: I-cache misses and D-cache read misses; 1: ARM instructions
 * and D-cache write misses) and read the counters: cycles, then the two events. */
void PmuSelect(int pair, uint32 out[3]);

void PmuRead(uint32 out[3]);

/* Puts the counters back as they were. */
void PmuStop(void);
