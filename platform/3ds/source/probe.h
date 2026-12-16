#pragma once
#include "rt.h"

/* Short measurements before the timed run, for reading its results: see probe.c. */

/* The CPU's clock in MHz, from a counted loop against the system tick. */
double ProbeClockMhz(void);

/* Nanoseconds a load, chasing pointers at random through bytes of memory: 8 KB stays in the
 * L1 data cache, 128 KB and 1 MB don't (a New 3DS's L2 holds both when on). 0 if out of
 * memory. */
double ProbeLoadWalk(uint32 bytes);

/* The model's name, from cfg. */
const char *ProbeModel(void);

/* Nonzero in Azahar (and Citra), which answer svcGetSystemInfo(0x20000) with their own id. */
bool ProbeEmulator(void);

/* Luma3DS's version as major * 100 + minor, or 0 when the kernel isn't Luma3DS. */
int ProbeLuma(void);
