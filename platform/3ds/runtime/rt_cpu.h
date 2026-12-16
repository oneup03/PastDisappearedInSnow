#pragma once
#include "types.h"

/* The 65816. See rt_cpu.c.
 *
 * Memory is a table of 8 KB pages over the 24-bit address space. A page that is plain memory has
 * its address there; one that isn't (registers, or ROM for writes) is NULL and goes to the Io
 * functions. Nothing here knows which game is running. */
enum {
    RT_PAGE_BITS = 13,
    RT_PAGE_SIZE = 1 << RT_PAGE_BITS,
    RT_PAGE_MASK = RT_PAGE_SIZE - 1,
    RT_PAGES = 1 << (24 - RT_PAGE_BITS),
};

/* Bits of p. */
enum {
    RT_P_C = 0x01, RT_P_Z = 0x02, RT_P_I = 0x04, RT_P_D = 0x08,
    RT_P_X = 0x10, RT_P_M = 0x20, RT_P_V = 0x40, RT_P_N = 0x80,
};

typedef struct RtCpu {
    const uint8 *read[RT_PAGES];
    uint8 *write[RT_PAGES];
    uint16 a, x, y, s, d, pc;
    uint8 db, pb, p;
    bool emulation;  /* only so that reset code can leave it */
    int32 clocks;    /* master clocks left to run; counts down, and may end below zero */
    uint32 instructions;
} RtCpu;

extern RtCpu g_rt_cpu;

/* Run until clocks reaches zero. That's looked at on jumps, calls, returns and taken branches
 * only, unless this was built with RT_CPU_EXACT, which looks after every instruction (so with
 * clocks = 1 it runs exactly one). */
void RtCpuRun(void);

/* Take an interrupt through a bank-0 vector (native mode). */
void RtCpuInterrupt(uint16 vector);

/* Supplied by the machine (rt.c), or by a test. clocks is up to date when they're called, and
 * an Io function may lower it to stop the CPU soon. */
uint8 RtIoRead(uint32 address);
void RtIoWrite(uint32 address, uint8 value);

/* WDM #n ($42 n): the runtime writes these over the routines it replaces. The registers are all
 * in g_rt_cpu, pc is after the instruction, and whatever this leaves there is used. */
void RtTrap(uint8 number);
