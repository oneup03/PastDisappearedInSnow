/* The 65816, for a 268 MHz ARM11 with 16 KB caches and no second level.
 *
 * One function holds a full set of instruction handlers for each combination of register widths
 * (rt_cpu_ops.inc, included four times), so a handler never tests a width and changing width is
 * only a jump into another table. The game sets its widths in nearly every routine.
 *
 * Flags: nz holds N in bit 31 and Z as "the low half is zero", which one instruction sets from a
 * result. c is 0 or 1. Bit 15 of v is V. I and D stay in g_rt_cpu.p, as they hardly ever change.
 *
 * Clocks are the console's master clocks: 6 for a byte read from ROM and for each internal
 * cycle, 8 for a byte of work RAM. That isn't exact, but it's near enough that the game runs out
 * of time, or doesn't, where it did on the console.
 *
 * Code is read through one pointer, so code pages that run into each other or jump to one another
 * within a bank must lie together in memory. ROM does. Nor may code run off a bank's end and on
 * from its start, except in the RT_CPU_EXACT build. */
#include "rt_cpu.h"

#include <string.h>

RtCpu g_rt_cpu;

#define C g_rt_cpu
#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)
#define INLINE static inline __attribute__((always_inline))
#define COLD static __attribute__((noinline))

#ifndef RT_CPU_COUNT
#define RT_CPU_COUNT 1  /* keep C.instructions */
#endif

/* Unaligned halfwords are fine on the ARM11, and the compiler knows it. */
INLINE uint32 Load16(const uint8 *p) {
    uint16 v;
    memcpy(&v, p, 2);
    return v;
}

INLINE void Store16(uint8 *p, uint32 v) {
    uint16 half = (uint16)v;
    memcpy(p, &half, 2);
}

/* ---- memory ------------------------------------------------------------------ */

/* What isn't plain memory, or is on two pages. The clock goes along in g_rt_cpu, as an Io
 * function may look at it or change it; `next` is where the second byte is. */
COLD uint32 SlowRead8(uint32 ea) { return RtIoRead(ea); }

COLD uint32 AnyRead8(uint32 ea) {
    const uint8 *page = C.read[ea >> RT_PAGE_BITS];
    return page ? page[ea & RT_PAGE_MASK] : RtIoRead(ea);
}

COLD void AnyWrite8(uint32 ea, uint32 v) {
    uint8 *page = C.write[ea >> RT_PAGE_BITS];
    if (page)
        page[ea & RT_PAGE_MASK] = (uint8)v;
    else
        RtIoWrite(ea, (uint8)v);
}

COLD uint32 SlowRead16(uint32 ea, uint32 next) {
    uint32 low = AnyRead8(ea);
    return low | AnyRead8(next) << 8;
}

COLD void SlowWrite16(uint32 ea, uint32 next, uint32 v) {
    AnyWrite8(ea, v & 0xFF);
    AnyWrite8(next, v >> 8 & 0xFF);
}

/* Pushes, and what an instruction changes in place, go high byte first. Only registers care. */
COLD void SlowWrite16High(uint32 ea, uint32 next, uint32 v) {
    AnyWrite8(next, v >> 8 & 0xFF);
    AnyWrite8(ea, v & 0xFF);
}

#define WITH_CLOCK(call) do { C.clocks = *clocks; call; *clocks = C.clocks; } while (0)

INLINE uint32 DoRead8(int32 *clocks, uint32 ea) {
    const uint8 *page = C.read[ea >> RT_PAGE_BITS];
    uint32 r;
    if (LIKELY(page != NULL))
        return page[ea & RT_PAGE_MASK];
    WITH_CLOCK(r = SlowRead8(ea));
    return r;
}

INLINE void DoWrite8(int32 *clocks, uint32 ea, uint32 v) {
    uint8 *page = C.write[ea >> RT_PAGE_BITS];
    if (LIKELY(page != NULL))
        page[ea & RT_PAGE_MASK] = (uint8)v;
    else
        WITH_CLOCK(RtIoWrite(ea, (uint8)v));
}

INLINE uint32 DoRead16(int32 *clocks, uint32 ea, uint32 wrap) {
    const uint8 *page = C.read[ea >> RT_PAGE_BITS];
    uint32 offset = ea & RT_PAGE_MASK, r;
    if (LIKELY(page != NULL && offset != RT_PAGE_MASK))
        return Load16(page + offset);
    WITH_CLOCK(r = SlowRead16(ea, (ea + 1) & wrap));
    return r;
}

INLINE void DoWrite16(int32 *clocks, uint32 ea, uint32 wrap, uint32 v, bool high_first) {
    uint8 *page = C.write[ea >> RT_PAGE_BITS];
    uint32 offset = ea & RT_PAGE_MASK;
    if (LIKELY(page != NULL && offset != RT_PAGE_MASK))
        Store16(page + offset, v);
    else if (high_first)
        WITH_CLOCK(SlowWrite16High(ea, (ea + 1) & wrap, v));
    else
        WITH_CLOCK(SlowWrite16(ea, (ea + 1) & wrap, v));
}

/* Zero: the direct page and the stack, which are in bank 0 and wrap at its end. */
#define Read8(ea) DoRead8(&clocks, ea)
#define Write8(ea, v) DoWrite8(&clocks, ea, v)
#define Read16(ea) DoRead16(&clocks, ea, 0xFFFFFF)
#define Write16(ea, v) DoWrite16(&clocks, ea, 0xFFFFFF, v, false)
#define Write16High(ea, v) DoWrite16(&clocks, ea, 0xFFFFFF, v, true)
#define Read16Zero(ea) DoRead16(&clocks, ea, 0xFFFF)
#define Write16Zero(ea, v) DoWrite16(&clocks, ea, 0xFFFF, v, false)
#define Write16ZeroHigh(ea, v) DoWrite16(&clocks, ea, 0xFFFF, v, true)
#define Read24Zero(ea) Read24From(&clocks, ea)

INLINE uint32 Read24From(int32 *clocks, uint32 ea) {
    uint32 low = DoRead16(clocks, ea, 0xFFFF);
    return low | DoRead8(clocks, (ea + 2) & 0xFFFF) << 16;
}

/* ---- decimal mode ------------------------------------------------------------- */

/* Digit by digit. Returns the result with carry in bit 16 and V in bit 17. */
COLD uint32 AddDecimal(uint32 a, uint32 v, uint32 carry, int digits, bool subtract) {
    uint32 result = 0, top = (uint32)digits * 4 - 1;
    uint32 overflow = 0;
    for (int i = 0; i < digits; i++) {
        uint32 shift = (uint32)i * 4;
        int digit = (int)(a >> shift & 15) + (int)(v >> shift & 15) + (int)carry;
        if (i == digits - 1) {
            uint32 binary = result | (uint32)digit << shift;
            overflow = (~(a ^ v) & (a ^ binary)) >> top & 1;
        }
        if (subtract) {
            carry = digit > 15;
            if (!carry)
                digit -= 6;
        } else {
            carry = digit > 9;
            if (carry)
                digit += 6;
        }
        result |= (uint32)(digit & 15) << shift;
    }
    return result | carry << 16 | overflow << 17;
}

/* ---- running ------------------------------------------------------------------ */

#define PACK_P() ((C.p & (RT_P_I | RT_P_D)) | c | ((nz & 0xFFFF) ? 0 : RT_P_Z) | \
                  (nz >> 24 & RT_P_N) | (v >> 9 & RT_P_V))
#define UNPACK_P(value) do { \
        uint32 p_ = (value); \
        C.p = (uint8)p_; \
        c = p_ & RT_P_C; \
        nz = (p_ & RT_P_N) << 24 | ((p_ & RT_P_Z) ^ RT_P_Z); \
        v = (p_ & RT_P_V) << 9; \
    } while (0)

#ifdef RT_CPU_EXACT
/* For the checker: code can be anywhere, and every instruction ends with a look at the clock. */
#define PC_DECL uint32 pc
#define SET_PC(value) (pc = (uint16)(value))
#define GUEST_PC() ((uint16)pc)
#define ADVANCE(n) (pc = (uint16)(pc + (n)))
#define OP8(n) Read8(pb << 16 | (uint16)(pc + (n)))
#define OP16(n) (OP8(n) | OP8((n) + 1) << 8)
#define OP24(n) (OP16(n) | OP8((n) + 2) << 16)
#else
#define PC_DECL const uint8 *pc, *bank
#define SET_BANK(value) do { \
        uint32 at_ = pb << 16 | (uint16)(value); \
        bank = C.read[at_ >> RT_PAGE_BITS] - (at_ & 0xFFFF & ~RT_PAGE_MASK); \
    } while (0)
#define SET_PC(value) (pc = bank + (uint16)(value))
#define GUEST_PC() ((uint16)(pc - bank))
#define ADVANCE(n) (pc += (n))
#define OP8(n) ((uint32)pc[n])
#define OP16(n) Load16(pc + (n))
#define OP24(n) (Load16(pc + (n)) | (uint32)pc[(n) + 2] << 16)
#endif
#ifndef SET_BANK
#define SET_BANK(value) ((void)0)
#endif

#define SAVE() do { \
        C.a = (uint16)a; C.x = (uint16)x; C.y = (uint16)y; C.s = (uint16)s; C.d = (uint16)d; \
        C.db = (uint8)(db >> 16); C.pb = (uint8)pb; C.pc = GUEST_PC(); C.clocks = clocks; \
        C.p = (uint8)(PACK_P() | (C.p & (RT_P_M | RT_P_X))); \
        COUNT_SAVE(); \
    } while (0)
#define LOAD() do { \
        a = C.a; x = C.x; y = C.y; s = C.s; d = C.d; db = (uint32)C.db << 16; pb = C.pb; \
        clocks = C.clocks; SET_BANK(C.pc); SET_PC(C.pc); UNPACK_P(C.p); \
    } while (0)

#if RT_CPU_COUNT
#define COUNT() (count++)
#define COUNT_SAVE() (C.instructions += count, count = 0)
#else
#define COUNT() ((void)0)
#define COUNT_SAVE() ((void)0)
#endif

#define CAT_(a, b, c) a##b##c
#define CAT(a, b, c) CAT_(a, b, c)

#define ROW(h, S) \
    &&op_##h##0##S, &&op_##h##1##S, &&op_##h##2##S, &&op_##h##3##S, &&op_##h##4##S, &&op_##h##5##S, \
    &&op_##h##6##S, &&op_##h##7##S, &&op_##h##8##S, &&op_##h##9##S, &&op_##h##A##S, &&op_##h##B##S, \
    &&op_##h##C##S, &&op_##h##D##S, &&op_##h##E##S, &&op_##h##F##S
#define TABLE(S) \
    ROW(0, S), ROW(1, S), ROW(2, S), ROW(3, S), ROW(4, S), ROW(5, S), ROW(6, S), ROW(7, S), \
    ROW(8, S), ROW(9, S), ROW(A, S), ROW(B, S), ROW(C, S), ROW(D, S), ROW(E, S), ROW(F, S)

/* The table for the widths in C.p. */
#define GO_WIDTHS() goto *kTables[C.p >> 4 & 3][OP8(0)]

#ifdef RT_CPU_EXACT
#define NEXT_IN(table) do { if (clocks <= 0) goto stop; COUNT(); goto *(table)[OP8(0)]; } while (0)
#else
#define NEXT_IN(table) do { COUNT(); goto *(table)[OP8(0)]; } while (0)
#endif

void RtCpuRun(void) {
    /* Indexed by the M and X bits of p. */
    static const void *const kTables[4][256] = {
        {TABLE(_00)}, {TABLE(_01)}, {TABLE(_10)}, {TABLE(_11)},
    };
    uint32 a, x, y, s, d, db, pb, nz, c, v;
    int32 clocks;
#if RT_CPU_COUNT
    uint32 count = 0;
#endif
    PC_DECL;

    if (C.clocks <= 0)
        return;
    LOAD();
    COUNT();
    GO_WIDTHS();

#define SUFFIX _00
#define M8 0
#define X8 0
#define TABLE_NOW kTables[0]
#include "rt_cpu_ops.inc"
#define SUFFIX _01
#define M8 0
#define X8 1
#define TABLE_NOW kTables[1]
#include "rt_cpu_ops.inc"
#define SUFFIX _10
#define M8 1
#define X8 0
#define TABLE_NOW kTables[2]
#include "rt_cpu_ops.inc"
#define SUFFIX _11
#define M8 1
#define X8 1
#define TABLE_NOW kTables[3]
#include "rt_cpu_ops.inc"

widths_changed:  /* C.p has the new ones */
    if ((C.p & RT_P_X) != 0) {
        x &= 0xFF;
        y &= 0xFF;
    }
    if (clocks <= 0)
        goto stop;
    COUNT();
    GO_WIDTHS();

stop:
    SAVE();
}

void RtCpuInterrupt(uint16 vector) {
    AnyWrite8(C.s, C.pb);
    AnyWrite8((uint16)(C.s - 1), C.pc >> 8);
    AnyWrite8((uint16)(C.s - 2), C.pc & 0xFF);
    AnyWrite8((uint16)(C.s - 3), C.p);
    C.s = (uint16)(C.s - 4);
    C.p = (uint8)((C.p | RT_P_I) & ~RT_P_D);
    C.pb = 0;
    C.pc = (uint16)SlowRead16(vector, vector + 1u);
    C.clocks -= 8 * 6 + 4 * 2;
}
