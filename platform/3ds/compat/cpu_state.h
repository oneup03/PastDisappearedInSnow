#pragma once
#include "types.h"

/* What the replaced routines in src/ see of the CPU. On the PC this is the framework's. */
typedef struct CpuState {
    uint16 A, X, Y, S, D;
    uint8 *ram;
} CpuState;

typedef enum RecompReturn { RECOMP_RETURN_NORMAL } RecompReturn;

extern CpuState g_cpu;
