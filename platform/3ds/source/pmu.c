/* The ARM11 MPCore's performance counters, for the second pass (hold L at launch).
 *
 * A cycle counter and two event counters in CP15 c15 (ARM DDI 0360F, 3.4.27-3.4.29): PMNC
 * (c12, 0) sets them up, CCNT (c12, 1), PMN0 (c12, 2) and PMN1 (c12, 3) count. They answer
 * only in a privileged mode, so they're reached through Luma3DS's svcCustomBackdoor (SVC
 * 0x80, Luma3DS 8 and later), which calls a function in supervisor mode with the SVC's r1-r3
 * in r0-r2, and hands back what it leaves in r0-r3. The functions below touch only CP15.
 *
 * The counters are the core's, not the thread's: they count all that core 0 runs, the
 * kernel, other threads and these readings included.
 */
#include "pmu.h"

#include <3ds.h>

/* PMNC: event 0 in bits 27-20, event 1 in 19-12, the overflow flags (written 1 to clear) in
 * 10-8, E (on) in bit 0. With D (bit 3) clear CCNT counts every cycle: 32 bits last 16 s at
 * 268 MHz, ample for one frame. Events from the MPCore's table (DDI 0360F, Table 3-41). */
enum {
    PMNC_ENABLE = 0x1,
    PMNC_OVERFLOWS = 0x700,
    EVENT_ICACHE_MISS = 0x00,
    EVENT_INSTRUCTIONS = 0x08,
    EVENT_DCACHE_READ_MISS = 0x0B,
    EVENT_DCACHE_WRITE_MISS = 0x0D,
};

__asm__(
    ".pushsection .text.PmuKernel, \"ax\", %progbits\n"
    ".arm\n"
    ".balign 4\n"
    /* r0: the Main ID register, to know the call got through. */
    ".global PmuKernelId\n"
    ".type PmuKernelId, %function\n"
    "PmuKernelId:\n"
    "mrc p15, 0, r0, c0, c0, 0\n"
    "bx lr\n"
    /* PMNC := r0; returns CCNT, PMN0, PMN1 and the PMNC before. */
    ".global PmuKernelSet\n"
    ".type PmuKernelSet, %function\n"
    "PmuKernelSet:\n"
    "mrc p15, 0, r3, c15, c12, 0\n"
    "mcr p15, 0, r0, c15, c12, 0\n"
    "mrc p15, 0, r0, c15, c12, 1\n"
    "mrc p15, 0, r1, c15, c12, 2\n"
    "mrc p15, 0, r2, c15, c12, 3\n"
    "bx lr\n"
    ".global PmuKernelRead\n"
    ".type PmuKernelRead, %function\n"
    "PmuKernelRead:\n"
    "mrc p15, 0, r0, c15, c12, 1\n"
    "mrc p15, 0, r1, c15, c12, 2\n"
    "mrc p15, 0, r2, c15, c12, 3\n"
    "bx lr\n"
    ".popsection\n");
void PmuKernelId(void);
void PmuKernelSet(void);
void PmuKernelRead(void);

static uint32 g_before;
static bool g_on;

static void KernelCall(void (*function)(void), uint32 argument, uint32 out[4]) {
    register uint32 r0 __asm__("r0") = (uint32)function;
    register uint32 r1 __asm__("r1") = argument;
    register uint32 r2 __asm__("r2") = 0;
    register uint32 r3 __asm__("r3") = 0;
    __asm__ volatile("svc 0x80" : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3) : : "r12", "lr", "cc", "memory");
    out[0] = r0;
    out[1] = r1;
    out[2] = r2;
    out[3] = r3;
}

static uint32 Pmnc(int pair) {
    uint32 event0 = pair ? EVENT_INSTRUCTIONS : EVENT_ICACHE_MISS;
    uint32 event1 = pair ? EVENT_DCACHE_WRITE_MISS : EVENT_DCACHE_READ_MISS;
    return event0 << 20 | event1 << 12 | PMNC_OVERFLOWS | PMNC_ENABLE;
}

bool PmuStart(const char **why) {
    s64 info = 0;
    if (R_SUCCEEDED(svcGetSystemInfo(&info, 0x20000, 0)) && info != 0) {
        *why = "an emulator has no svcCustomBackdoor";
        return false;
    }
    info = 0;
    if (R_FAILED(svcGetSystemInfo(&info, 0x10000, 0)) || GET_VERSION_MAJOR((uint32)info) < 8) {
        *why = "needs Luma3DS 8 or later";
        return false;
    }
    uint32 out[4];
    KernelCall(PmuKernelId, 0, out);
    /* An ARM11 MPCore: implementer 0x41, part 0xB02. */
    if (out[0] >> 24 != 0x41 || (out[0] >> 4 & 0xFFF) != 0xB02) {
        *why = "the call didn't reach the CPU";
        return false;
    }
    KernelCall(PmuKernelSet, Pmnc(0), out);
    g_before = out[3];
    g_on = true;
    return true;
}

void PmuSelect(int pair, uint32 out[3]) {
    uint32 r[4];
    KernelCall(PmuKernelSet, Pmnc(pair), r);
    out[0] = r[0];
    out[1] = r[1];
    out[2] = r[2];
}

void PmuRead(uint32 out[3]) {
    uint32 r[4];
    KernelCall(PmuKernelRead, 0, r);
    out[0] = r[0];
    out[1] = r[1];
    out[2] = r[2];
}

void PmuStop(void) {
    if (!g_on)
        return;
    uint32 out[4];
    KernelCall(PmuKernelSet, g_before & ~(uint32)PMNC_OVERFLOWS, out);
    g_on = false;
}
