/* cpu_fuzz: checks the 65816 in ../runtime/rt_cpu.c against LakeSnes's interpreter
 * (snesrecomp/runner/src/snes/interp816.c, MIT) on the PC. See the Makefile.
 *
 * Single mode gives both the same random registers and memory, runs one instruction, and
 * compares the registers, what plain memory holds afterwards, and every I/O access in order.
 * Every opcode is run with every M/X. Native mode only. Interrupts go through RtCpuInterrupt.
 * Multi mode runs short random programs and compares at the end only, which catches state kept
 * wrongly between instructions (lazy flags, cached widths). It ends each program with WDM #$FF,
 * whose trap sets clocks to 0, then BRA to itself.
 * --clocks prints clocks used per opcode and M/X against the reference's cycles: 6 a cycle,
 * plus 2 for each byte of work RAM read or written.
 *
 * Memory is 8 data pages of 8 KB behind a random 24-bit map, so pages alias each other, plus 25%
 * of pages that go to RtIoRead/RtIoWrite and 12% that are read-only (writes go to I/O). I/O
 * reads return a hash of the address, the same for both cores. Code is in read-only pages of
 * its own, which lie together in bank order as ROM does, since rt_cpu.c fetches through one
 * pointer per bank.
 *
 * Where the reference differs from the real 65816 (native mode):
 * - PEA $C2AE also clears Y (a hack for one game). That operand is never generated.
 * - BRK prints a line to stderr unless its hook is off; it's turned off here.
 * Its 16-bit accesses: reads low byte then high; stores low then high; read-modify-write
 * writes high then low; pushes go high then low (down the stack); BRK, COP and interrupts push
 * PB, PCH, PCL, P. Those orders are what's compared for I/O. */
#define _DEFAULT_SOURCE
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "interp816.h"
#include "rt_cpu.h"

/* rt_cpu.c defines this; the weak copy only lets the checker link against a core that doesn't. */
__attribute__((weak)) RtCpu g_rt_cpu;

#ifdef RT_CPU_EXACT
#define BUILD_NAME "exact"
#else
#define BUILD_NAME "lazy"
#endif

enum {
    PAGE = RT_PAGE_SIZE,
    NDATA = 8,
    CODE_PHYS = NDATA,  /* then 8 code pages, one 64 KB block in bank order, never written */
    NPHYS = NDATA + 8,
    MAX_IO = 1 << 15,
    MAX_DIFF = 1 << 15,
    MAX_UNDO = 4096,
    MAX_OVERRIDE = 256,
    MOVE_LIMIT = 70000,
    MULTI_CLOCKS = 10000000,
};

/* ---- Opcode table ---- */

enum {
    IMP, IMM_M, IMM_X, IMM8, IMM16, DP, DPX, DPY, IDP, IDX, IDY, IDL, ILY, SR, ISY,
    ABS, ABX, ABY, ABL, ALX, IND, IAX, IAL, REL, RLL, BM,
};

static const char *const kModeText[] = {
    "", "#", "#", "#", "#16", "dp", "dp,X", "dp,Y", "(dp)", "(dp,X)", "(dp),Y", "[dp]", "[dp],Y",
    "sr,S", "(sr,S),Y", "abs", "abs,X", "abs,Y", "long", "long,X", "(abs)", "(abs,X)", "[abs]",
    "rel", "rel16", "src,dst",
};

typedef struct { char name[4]; uint8 mode; } OpInfo;

static const OpInfo kOps[256] = {
    {"BRK", IMM8}, {"ORA", IDX}, {"COP", IMM8}, {"ORA", SR}, {"TSB", DP}, {"ORA", DP}, {"ASL", DP}, {"ORA", IDL},
    {"PHP", IMP}, {"ORA", IMM_M}, {"ASL", IMP}, {"PHD", IMP}, {"TSB", ABS}, {"ORA", ABS}, {"ASL", ABS}, {"ORA", ABL},
    {"BPL", REL}, {"ORA", IDY}, {"ORA", IDP}, {"ORA", ISY}, {"TRB", DP}, {"ORA", DPX}, {"ASL", DPX}, {"ORA", ILY},
    {"CLC", IMP}, {"ORA", ABY}, {"INC", IMP}, {"TCS", IMP}, {"TRB", ABS}, {"ORA", ABX}, {"ASL", ABX}, {"ORA", ALX},
    {"JSR", ABS}, {"AND", IDX}, {"JSL", ABL}, {"AND", SR}, {"BIT", DP}, {"AND", DP}, {"ROL", DP}, {"AND", IDL},
    {"PLP", IMP}, {"AND", IMM_M}, {"ROL", IMP}, {"PLD", IMP}, {"BIT", ABS}, {"AND", ABS}, {"ROL", ABS}, {"AND", ABL},
    {"BMI", REL}, {"AND", IDY}, {"AND", IDP}, {"AND", ISY}, {"BIT", DPX}, {"AND", DPX}, {"ROL", DPX}, {"AND", ILY},
    {"SEC", IMP}, {"AND", ABY}, {"DEC", IMP}, {"TSC", IMP}, {"BIT", ABX}, {"AND", ABX}, {"ROL", ABX}, {"AND", ALX},
    {"RTI", IMP}, {"EOR", IDX}, {"WDM", IMM8}, {"EOR", SR}, {"MVP", BM}, {"EOR", DP}, {"LSR", DP}, {"EOR", IDL},
    {"PHA", IMP}, {"EOR", IMM_M}, {"LSR", IMP}, {"PHK", IMP}, {"JMP", ABS}, {"EOR", ABS}, {"LSR", ABS}, {"EOR", ABL},
    {"BVC", REL}, {"EOR", IDY}, {"EOR", IDP}, {"EOR", ISY}, {"MVN", BM}, {"EOR", DPX}, {"LSR", DPX}, {"EOR", ILY},
    {"CLI", IMP}, {"EOR", ABY}, {"PHY", IMP}, {"TCD", IMP}, {"JML", ABL}, {"EOR", ABX}, {"LSR", ABX}, {"EOR", ALX},
    {"RTS", IMP}, {"ADC", IDX}, {"PER", RLL}, {"ADC", SR}, {"STZ", DP}, {"ADC", DP}, {"ROR", DP}, {"ADC", IDL},
    {"PLA", IMP}, {"ADC", IMM_M}, {"ROR", IMP}, {"RTL", IMP}, {"JMP", IND}, {"ADC", ABS}, {"ROR", ABS}, {"ADC", ABL},
    {"BVS", REL}, {"ADC", IDY}, {"ADC", IDP}, {"ADC", ISY}, {"STZ", DPX}, {"ADC", DPX}, {"ROR", DPX}, {"ADC", ILY},
    {"SEI", IMP}, {"ADC", ABY}, {"PLY", IMP}, {"TDC", IMP}, {"JMP", IAX}, {"ADC", ABX}, {"ROR", ABX}, {"ADC", ALX},
    {"BRA", REL}, {"STA", IDX}, {"BRL", RLL}, {"STA", SR}, {"STY", DP}, {"STA", DP}, {"STX", DP}, {"STA", IDL},
    {"DEY", IMP}, {"BIT", IMM_M}, {"TXA", IMP}, {"PHB", IMP}, {"STY", ABS}, {"STA", ABS}, {"STX", ABS}, {"STA", ABL},
    {"BCC", REL}, {"STA", IDY}, {"STA", IDP}, {"STA", ISY}, {"STY", DPX}, {"STA", DPX}, {"STX", DPY}, {"STA", ILY},
    {"TYA", IMP}, {"STA", ABY}, {"TXS", IMP}, {"TXY", IMP}, {"STZ", ABS}, {"STA", ABX}, {"STZ", ABX}, {"STA", ALX},
    {"LDY", IMM_X}, {"LDA", IDX}, {"LDX", IMM_X}, {"LDA", SR}, {"LDY", DP}, {"LDA", DP}, {"LDX", DP}, {"LDA", IDL},
    {"TAY", IMP}, {"LDA", IMM_M}, {"TAX", IMP}, {"PLB", IMP}, {"LDY", ABS}, {"LDA", ABS}, {"LDX", ABS}, {"LDA", ABL},
    {"BCS", REL}, {"LDA", IDY}, {"LDA", IDP}, {"LDA", ISY}, {"LDY", DPX}, {"LDA", DPX}, {"LDX", DPY}, {"LDA", ILY},
    {"CLV", IMP}, {"LDA", ABY}, {"TSX", IMP}, {"TYX", IMP}, {"LDY", ABX}, {"LDA", ABX}, {"LDX", ABY}, {"LDA", ALX},
    {"CPY", IMM_X}, {"CMP", IDX}, {"REP", IMM8}, {"CMP", SR}, {"CPY", DP}, {"CMP", DP}, {"DEC", DP}, {"CMP", IDL},
    {"INY", IMP}, {"CMP", IMM_M}, {"DEX", IMP}, {"WAI", IMP}, {"CPY", ABS}, {"CMP", ABS}, {"DEC", ABS}, {"CMP", ABL},
    {"BNE", REL}, {"CMP", IDY}, {"CMP", IDP}, {"CMP", ISY}, {"PEI", DP}, {"CMP", DPX}, {"DEC", DPX}, {"CMP", ILY},
    {"CLD", IMP}, {"CMP", ABY}, {"PHX", IMP}, {"STP", IMP}, {"JML", IAL}, {"CMP", ABX}, {"DEC", ABX}, {"CMP", ALX},
    {"CPX", IMM_X}, {"SBC", IDX}, {"SEP", IMM8}, {"SBC", SR}, {"CPX", DP}, {"SBC", DP}, {"INC", DP}, {"SBC", IDL},
    {"INX", IMP}, {"SBC", IMM_M}, {"NOP", IMP}, {"XBA", IMP}, {"CPX", ABS}, {"SBC", ABS}, {"INC", ABS}, {"SBC", ABL},
    {"BEQ", REL}, {"SBC", IDY}, {"SBC", IDP}, {"SBC", ISY}, {"PEA", IMM16}, {"SBC", DPX}, {"INC", DPX}, {"SBC", ILY},
    {"SED", IMP}, {"SBC", ABY}, {"PLX", IMP}, {"XCE", IMP}, {"JSR", IAX}, {"SBC", ABX}, {"INC", ABX}, {"SBC", ALX},
};

static int Length(int op, uint8 p) {
    switch (kOps[op].mode) {
    case IMP: return 1;
    case IMM_M: return p & RT_P_M ? 2 : 3;
    case IMM_X: return p & RT_P_X ? 2 : 3;
    case ABS: case ABX: case ABY: case IND: case IAX: case IAL: case RLL: case BM: case IMM16:
        return 3;
    case ABL: case ALX: return 4;
    default: return 2;
    }
}

static bool IsAdcSbc(int op) { return !strcmp(kOps[op].name, "ADC") || !strcmp(kOps[op].name, "SBC"); }
static bool IsMove(int op) { return op == 0x44 || op == 0x54; }

/* Failure classes, reported apart so each can be decided on. */
enum { C_NORMAL, C_DECIMAL, C_BRK, C_COP, C_WAI, C_STP, C_WDM, C_XCE, C_INT, C_MULTI, C_MULTI_DEC, NCLASS };
static const char *const kClassName[NCLASS] = {
    "normal", "decimal ADC/SBC", "BRK", "COP", "WAI", "STP", "WDM", "XCE", "interrupt",
    "programs", "programs using decimal",
};

static int ClassOf(int op, uint8 p) {
    switch (op) {
    case 0x00: return C_BRK;
    case 0x02: return C_COP;
    case 0xcb: return C_WAI;
    case 0xdb: return C_STP;
    case 0x42: return C_WDM;
    case 0xfb: return C_XCE;
    }
    return IsAdcSbc(op) && (p & RT_P_D) ? C_DECIMAL : C_NORMAL;
}

/* ---- Random numbers ---- */

static uint64 g_rng;

static uint64 Rand(void) {
    uint64 z = (g_rng += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}
static uint32 Below(uint32 n) { return (uint32)(Rand() % n); }
static bool Chance(int pct) { return Below(100) < (uint32)pct; }
static uint16 Pick(const uint16 *edges, int n, int pct, uint16 mask) {
    return Chance(pct) ? edges[Below(n)] : (uint16)(Rand() & mask);
}
#define PICK(e, pct, mask) Pick(e, (int)(sizeof(e) / sizeof(e[0])), pct, mask)

static void Seed(uint64 seed, uint64 stream, uint64 index) {
    g_rng = seed * 0x2545f4914f6cdd1dull + stream * 0x9e3779b97f4a7c15ull + index;
    Rand();
}

static const uint16 kEdgeA[] = {0x0000, 0x0001, 0x007f, 0x0080, 0x00ff, 0x0100, 0x7fff, 0x8000,
                                0xffff, 0xff00, 0x0999, 0x9999, 0x8080, 0x0099};
static const uint16 kEdgeIndex[] = {0x0000, 0x0001, 0x00fe, 0x00ff, 0x0100, 0x7fff, 0x8000, 0xfffe, 0xffff};
static const uint16 kEdgeS[] = {0x0000, 0x0001, 0x0002, 0x00ff, 0x0100, 0x01ff, 0x1fff, 0x2000,
                                0x2001, 0xfffd, 0xfffe, 0xffff};
static const uint16 kEdgeD[] = {0x0000, 0x00ff, 0x0100, 0x1f00, 0x1fff, 0xff00, 0xff80, 0xfff0, 0xfffe, 0xffff};
static const uint16 kEdgePc[] = {0x0000, 0x1ffe, 0x1fff, 0x2000, 0x8000, 0xdfff, 0xfffc, 0xfffd, 0xfffe, 0xffff};
static const uint16 kEdgeBank[] = {0x00, 0x01, 0x3f, 0x7e, 0x7f, 0x80, 0xfe, 0xff};
static const uint16 kEdgeAbs[] = {0x0000, 0x0001, 0x1ffe, 0x1fff, 0x2000, 0x7fff, 0x8000, 0xdfff, 0xfffe, 0xffff};
static const uint16 kEdgeDp[] = {0x00, 0x01, 0x7f, 0x80, 0xfe, 0xff};
static const uint16 kEdgeImm[] = {0x0000, 0x0001, 0x007f, 0x0080, 0x00ff, 0x0100, 0x7fff, 0x8000,
                                  0xffff, 0x0009, 0x0099, 0x9999, 0x0909};
static const uint16 kEdgePtr[] = {0x0000, 0x1ffe, 0x1fff, 0x7fff, 0xdfff, 0xff00, 0xfffe, 0xffff};

/* ---- Memory ---- */

static uint8 *g_phys[NPHYS], *g_gold[NPHYS];
static int8 g_vread[RT_PAGES], g_vwrite[RT_PAGES];  /* data page, or -1 for I/O */
static int g_home[NPHYS];                            /* a virtual page that writes each */
static const uint8 *g_tab_read[RT_PAGES];            /* the same, as the core's tables */
static uint8 *g_tab_write[RT_PAGES];

static void SetPage(int i, int r, int w) {
    g_vread[i] = r;
    g_vwrite[i] = w;
    g_tab_read[i] = r >= 0 ? g_phys[r] : NULL;
    g_tab_write[i] = w >= 0 ? g_phys[w] : NULL;
}

typedef struct { uint8 page; uint16 off; uint8 old; } Undo;
static Undo g_undo[MAX_UNDO];
static int g_nundo;

typedef struct { uint32 addr; uint8 value; } Override;
static Override g_override[MAX_OVERRIDE];
static int g_noverride;
static uint64 g_io_salt;

static uint8 IoValue(uint32 a) {
    for (int i = g_noverride - 1; i >= 0; i--)
        if (g_override[i].addr == a)
            return g_override[i].value;
    return (uint8)(((a ^ g_io_salt) * 0x9e3779b97f4a7c15ull) >> 56);
}

static bool IsWram(uint32 a) {
    uint8 b = a >> 16;
    return b == 0x7e || b == 0x7f || (!(b & 0x40) && (a & 0xffff) < 0x2000);
}

/* Set what a read of a sees, in the golden copy both cores start from. */
static bool Poke(uint32 a, uint8 v) {
    a &= 0xffffff;
    int pg = g_vread[a >> RT_PAGE_BITS];
    if (pg >= 0) {
        if (g_nundo == MAX_UNDO)
            return false;
        uint16 off = a & RT_PAGE_MASK;
        g_undo[g_nundo++] = (Undo){(uint8)pg, off, g_gold[pg][off]};
        g_gold[pg][off] = g_phys[pg][off] = v;
    } else {
        if (g_noverride == MAX_OVERRIDE)
            return false;
        g_override[g_noverride++] = (Override){a, v};
    }
    return true;
}

static uint8 Peek(uint32 a) {
    a &= 0xffffff;
    int pg = g_vread[a >> RT_PAGE_BITS];
    return pg >= 0 ? g_phys[pg][a & RT_PAGE_MASK] : IoValue(a);
}

static void UndoPokes(void) {
    while (g_nundo > 0) {
        Undo *u = &g_undo[--g_nundo];
        g_gold[u->page][u->off] = g_phys[u->page][u->off] = u->old;
    }
    g_noverride = 0;
}

/* A quarter of pages are I/O, an eighth read-only, the rest memory. */
static void RandomMapping(void) {
    uint64 h = Rand();
    for (int i = 0; i < RT_PAGES; i++) {
        h = (h ^ (h >> 29)) * 0xbf58476d1ce4e5b9ull + i;
        uint32 r = h >> 32;
        int kind = r & 0xff;
        int pg = (int)(((r >> 8) & 0xffff) * NDATA >> 16);
        if (kind < 64)
            SetPage(i, -1, -1);
        else
            SetPage(i, pg, kind < 96 ? -1 : pg);
    }
}

static void FindHomes(void) {
    for (int p = 0; p < NPHYS; p++)
        g_home[p] = -1;
    for (int i = 0; i < RT_PAGES; i++) {
        if (g_vwrite[i] >= 0 && g_home[g_vwrite[i]] < 0)
            g_home[g_vwrite[i]] = i;
        if (g_vread[i] >= 0 && g_home[g_vread[i]] < 0)
            g_home[g_vread[i]] = i;
    }
}

/* ---- What a run did ---- */

typedef struct { uint16 a, x, y, s, d, pc; uint8 db, pb, p; bool e; } State;
typedef struct { uint32 addr; uint8 value; bool write; } IoAccess;
typedef struct { uint32 where; uint8 value; } Diff;  /* data page << 13 | offset */

typedef struct Result {
    State st;
    IoAccess *io;
    int nio;
    bool io_full;
    Diff *diff;
    int ndiff;
    int64 clocks;     /* core: clocks used; reference: the cost model */
    uint32 wram;      /* reference: work RAM bytes accessed */
    uint32 steps;     /* reference: opcodes run; core: its instruction count */
    int ntraps;
    uint8 trap_num;
    uint32 trap_pc;
    int misuse;       /* core: I/O called for a page that has memory, or a bad address */
} Result;

static IoAccess g_io_buf[3][MAX_IO];
static Diff g_diff_buf[2][MAX_DIFF];
static Result g_ref = {.io = g_io_buf[0], .diff = g_diff_buf[0]};
static Result g_core = {.io = g_io_buf[1], .diff = g_diff_buf[1]};
static Result g_scratch = {.io = g_io_buf[2]};
static Result *g_res = &g_scratch;

static void ClearResult(Result *r) {
    r->nio = 0;
    r->io_full = false;
    r->ndiff = 0;
    r->clocks = 0;
    r->wram = 0;
    r->steps = 0;
    r->ntraps = 0;
    r->misuse = 0;
}

static void LogIo(uint32 a, uint8 v, bool write) {
    Result *r = g_res;
    if (r->nio < MAX_IO)
        r->io[r->nio++] = (IoAccess){a, v, write};
    else
        r->io_full = true;
}

/* Coverage of the edges that matter, seen in the reference's own accesses. */
enum { E_PAGE, E_BANK_CARRY, E_BANK0_WRAP, E_BANK_WRAP, NEDGE };
static const char *const kEdgeName[NEDGE] = {
    "8 KB page crossed", "carry into the next bank", "bank 0 wrap $FFFF->$0000",
    "wrap within another bank",
};
static uint64 g_edges[NEDGE];
static uint32 g_last_access;
static bool g_track;

static void Track(uint32 a) {
    if (IsWram(a))
        g_res->wram++;
    if (!g_track)
        return;
    uint32 l = g_last_access;
    g_last_access = a;
    if (a == ((l + 1) & 0xffffff) && !(a & RT_PAGE_MASK)) {
        g_edges[E_PAGE]++;
        if (!(a & 0xffff))
            g_edges[E_BANK_CARRY]++;
    } else if ((l & 0xffff) == 0xffff && a == (l & 0xff0000)) {
        g_edges[l >> 16 ? E_BANK_WRAP : E_BANK0_WRAP]++;
    }
}

/* Probe runs list every address the reference reads. */
static bool g_probe;
static uint32 g_probe_reads[64];
static int g_probe_n;

static uint8 RefRead(void *mem, uint32 a) {
    (void)mem;
    a &= 0xffffff;
    Track(a);
    if (g_probe && g_probe_n < 64)
        g_probe_reads[g_probe_n++] = a;
    int pg = g_vread[a >> RT_PAGE_BITS];
    if (pg >= 0)
        return g_phys[pg][a & RT_PAGE_MASK];
    uint8 v = IoValue(a);
    LogIo(a, v, false);
    return v;
}

static void RefWrite(void *mem, uint32 a, uint8 v) {
    (void)mem;
    a &= 0xffffff;
    Track(a);
    int pg = g_vwrite[a >> RT_PAGE_BITS];
    if (pg >= 0)
        g_phys[pg][a & RT_PAGE_MASK] = v;
    else
        LogIo(a, v, true);
}

static bool g_multi;

uint8 RtIoRead(uint32 a) {
    if (a > 0xffffff || g_rt_cpu.read[a >> RT_PAGE_BITS])
        g_res->misuse++;
    a &= 0xffffff;
    uint8 v = IoValue(a);
    LogIo(a, v, false);
    return v;
}

void RtIoWrite(uint32 a, uint8 v) {
    if (a > 0xffffff || g_rt_cpu.write[a >> RT_PAGE_BITS])
        g_res->misuse++;
    LogIo(a & 0xffffff, v, true);
}

void RtTrap(uint8 number) {
    Result *r = g_res;
    /* A program may run a $42 of its own, by returning into the middle of an instruction. */
    if (g_multi && number != 0xff)
        return;
    if (!r->ntraps++) {
        r->trap_num = number;
        r->trap_pc = (uint32)g_rt_cpu.pb << 16 | g_rt_cpu.pc;
    }
    if (g_multi)
        g_rt_cpu.clocks = 0;
}

/* Plain memory that changed, then put it back. */
static void CollectDiffs(Result *r) {
    if (r)
        r->ndiff = 0;
    for (int p = 0; p < NPHYS; p++) {
        if (!memcmp(g_phys[p], g_gold[p], PAGE))
            continue;
        for (int o = 0; o < PAGE; o++)
            if (g_phys[p][o] != g_gold[p][o] && r && r->diff && r->ndiff < MAX_DIFF)
                r->diff[r->ndiff++] = (Diff){(uint32)(p << RT_PAGE_BITS | o), g_phys[p][o]};
        memcpy(g_phys[p], g_gold[p], PAGE);
    }
}

/* ---- The two cores ---- */

static Interp816 *g_ref_cpu;

static void RefSetup(const State *s) {
    Interp816 *c = g_ref_cpu;
    c->a = s->a;
    c->x = s->x;
    c->y = s->y;
    c->sp = s->s;
    c->dp = s->d;
    c->pc = s->pc;
    c->k = s->pb;
    c->db = s->db;
    c->e = s->e;
    interp816_setFlags(c, s->p);
    c->waiting = c->stopped = c->nmiWanted = c->irqWanted = false;
}

static void RefState(State *s) {
    Interp816 *c = g_ref_cpu;
    *s = (State){c->a, c->x, c->y, c->sp, c->dp, c->pc, c->db, c->k, interp816_getFlags(c), c->e};
}

static void CoreSetup(const State *s, int32 clocks) {
    memcpy(g_rt_cpu.read, g_tab_read, sizeof(g_tab_read));
    memcpy(g_rt_cpu.write, g_tab_write, sizeof(g_tab_write));
    g_rt_cpu.a = s->a;
    g_rt_cpu.x = s->x;
    g_rt_cpu.y = s->y;
    g_rt_cpu.s = s->s;
    g_rt_cpu.d = s->d;
    g_rt_cpu.pc = s->pc;
    g_rt_cpu.db = s->db;
    g_rt_cpu.pb = s->pb;
    g_rt_cpu.p = s->p;
    g_rt_cpu.emulation = s->e;
    g_rt_cpu.clocks = clocks;
    g_rt_cpu.instructions = 0;
}

static void CoreState(State *s) {
    RtCpu *c = &g_rt_cpu;
    *s = (State){c->a, c->x, c->y, c->s, c->d, c->pc, c->db, c->pb, c->p, c->emulation};
}

/* ---- Comparing and reporting ---- */

enum {
    K_REGS = 1, K_MEMORY = 2, K_IO = 4, K_IO_ORDER = 8, K_TRAP = 16, K_COUNT = 32, K_MISUSE = 64,
    K_HANG = 128,
};
static const char *const kKindName[] = {
    "registers", "memory", "I/O accesses", "I/O order", "trap", "instruction count",
    "I/O call for a memory page", "didn't finish",
};

static bool StateEq(const State *a, const State *b) {
    return a->a == b->a && a->x == b->x && a->y == b->y && a->s == b->s && a->d == b->d &&
           a->pc == b->pc && a->db == b->db && a->pb == b->pb && a->p == b->p && a->e == b->e;
}

static int CmpIo(const void *x, const void *y) {
    const IoAccess *a = x, *b = y;
    if (a->write != b->write) return a->write - b->write;
    if (a->addr != b->addr) return a->addr < b->addr ? -1 : 1;
    return a->value - b->value;
}

static int CompareIo(const Result *r, const Result *c) {
    if (r->nio == c->nio && !memcmp(r->io, c->io, sizeof(IoAccess) * r->nio))
        return 0;
    if (r->nio != c->nio)
        return K_IO;
    static IoAccess a[MAX_IO], b[MAX_IO];
    memcpy(a, r->io, sizeof(IoAccess) * r->nio);
    memcpy(b, c->io, sizeof(IoAccess) * c->nio);
    qsort(a, r->nio, sizeof(IoAccess), CmpIo);
    qsort(b, c->nio, sizeof(IoAccess), CmpIo);
    for (int i = 0; i < r->nio; i++)
        if (a[i].addr != b[i].addr || a[i].value != b[i].value || a[i].write != b[i].write)
            return K_IO;
    return K_IO_ORDER;
}

static int Compare(void) {
    int k = 0;
    if (!StateEq(&g_ref.st, &g_core.st))
        k |= K_REGS;
    if (g_ref.ndiff != g_core.ndiff || memcmp(g_ref.diff, g_core.diff, sizeof(Diff) * g_ref.ndiff))
        k |= K_MEMORY;
    k |= CompareIo(&g_ref, &g_core);
    if (g_core.misuse)
        k |= K_MISUSE;
    return k;
}

static void FlagText(uint8 p, char *out) {
    const char *names = "czidxmvn";
    for (int i = 0; i < 8; i++)
        out[7 - i] = p & (1 << i) ? names[i] - 32 : names[i];
    out[8] = 0;
}

static void PrintState(const char *tag, const State *s) {
    char f[9];
    FlagText(s->p, f);
    printf("  %-7s A=%04X X=%04X Y=%04X S=%04X D=%04X DB=%02X PB=%02X PC=%04X P=%02X %s%s\n", tag,
           s->a, s->x, s->y, s->s, s->d, s->db, s->pb, s->pc, s->p, f, s->e ? " EMULATION" : "");
}

static void PrintDiffs(const char *tag, const Result *r) {
    printf("  %-7s memory:", tag);
    if (!r->ndiff)
        printf(" none");
    for (int i = 0; i < r->ndiff && i < 12; i++) {
        int p = r->diff[i].where >> RT_PAGE_BITS, o = r->diff[i].where & RT_PAGE_MASK;
        uint32 v = g_home[p] >= 0 ? (uint32)g_home[p] << RT_PAGE_BITS | o : 0;
        printf(" %02X:%04X=%02X", v >> 16, v & 0xffff, r->diff[i].value);
    }
    if (r->ndiff > 12)
        printf(" ... (%d)", r->ndiff);
    printf("\n");
}

static void PrintIo(const char *tag, const Result *r) {
    printf("  %-7s I/O:   ", tag);
    if (!r->nio)
        printf(" none");
    for (int i = 0; i < r->nio && i < 12; i++)
        printf(" %c%02X:%04X=%02X", r->io[i].write ? 'W' : 'R', r->io[i].addr >> 16,
               r->io[i].addr & 0xffff, r->io[i].value);
    if (r->nio > 12)
        printf(" ... (%d)", r->nio);
    printf("\n");
}

static void PrintKinds(int k) {
    for (int i = 0; i < 8; i++)
        if (k & (1 << i))
            printf(" [%s]", kKindName[i]);
}

static void PrintTrap(const Result *r) {
    if (r->ntraps)
        printf("  core    RtTrap called %d time(s), first with $%02X at PC %02X:%04X\n", r->ntraps,
               r->trap_num, r->trap_pc >> 16, r->trap_pc & 0xffff);
    else
        printf("  core    RtTrap not called\n");
}

/* ---- Options and totals ---- */

static uint64 g_seed;
static int g_count = 300, g_programs = 20000, g_max_fail = 20, g_only_op = -1;
static bool g_clocks, g_verbose;
static const char *g_only;
static int64 g_only_test = -1;
static const char *g_prog = "cpu_fuzz";

static uint32 g_tests[256][4], g_fails[256][4];
static uint32 g_class_tests[NCLASS], g_class_fails[NCLASS];
static bool g_printed[NCLASS][256];
static int g_distinct_normal;
static bool g_stop;

typedef struct { uint32 n, over; int64 core, model; int32 worst; } ClockStat;
static ClockStat g_clock_stat[256][4];

static const char *g_test_kind = "";
static int64 g_test_index;

static void OnSignal(int sig) {
    char buf[160];
    int n = snprintf(buf, sizeof(buf), "\n%s: %s in %s test %lld; repeat with --seed %llu --only %s --test %lld\n",
                     g_prog, sig == SIGALRM ? "timeout" : "crash", g_test_kind, (long long)g_test_index,
                     (unsigned long long)g_seed, g_test_kind, (long long)g_test_index);
    if (n > 0 && write(1, buf, n) < 0)
        _exit(3);
    _exit(3);
}

/* Counts a failure, and prints it if it's the first for its class and key. */
static bool Fail(int cls, int key, int op, int mx, int kinds, const State *before, const uint8 *code,
                 int len, const char *extra) {
    g_class_fails[cls]++;
    if (op >= 0 && mx >= 0)
        g_fails[op][mx]++;
    if (g_printed[cls][key] && !g_verbose)
        return false;
    if (!g_printed[cls][key] && cls == C_NORMAL && ++g_distinct_normal >= g_max_fail && g_max_fail > 0)
        g_stop = true;
    g_printed[cls][key] = true;
    if (op >= 0)
        printf("FAIL %s %s (op %02X) M=%d X=%d [%s]", kOps[op].name, kModeText[kOps[op].mode], op,
               !!(before->p & RT_P_M), !!(before->p & RT_P_X), kClassName[cls]);
    else
        printf("FAIL [%s]", kClassName[cls]);
    PrintKinds(kinds);
    printf("\n  repeat: %s --seed %llu --only %s --test %lld\n", g_prog, (unsigned long long)g_seed,
           g_test_kind, (long long)g_test_index);
    if (extra)
        printf("  %s\n", extra);
    if (code) {
        printf("  code    %02X:%04X:", before->pb, before->pc);
        for (int i = 0; i < len; i++)
            printf(" %02X", code[i]);
        printf("\n");
    }
    PrintState("before", before);
    PrintState("ref", &g_ref.st);
    PrintState("core", &g_core.st);
    if (kinds & K_MEMORY) {
        FindHomes();
        PrintDiffs("ref", &g_ref);
        PrintDiffs("core", &g_core);
    }
    if (kinds & (K_IO | K_IO_ORDER | K_MISUSE)) {
        PrintIo("ref", &g_ref);
        PrintIo("core", &g_core);
        if (g_core.misuse)
            printf("  core    called RtIoRead/RtIoWrite %d time(s) for a page that has memory\n",
                   g_core.misuse);
    }
    if (kinds & K_TRAP)
        PrintTrap(&g_core);
    if (kinds & K_COUNT)
        printf("  core    counted %u instructions\n", g_core.steps);
    fflush(stdout);
    return true;
}

/* ---- Single instructions ---- */

static State RandomState(int op, int mx) {
    State s = {0};
    s.p = (uint8)(Rand() & ~(RT_P_M | RT_P_X | RT_P_D));
    if (mx & 2) s.p |= RT_P_M;
    if (mx & 1) s.p |= RT_P_X;
    if (Chance(IsAdcSbc(op) ? 50 : 15)) s.p |= RT_P_D;
    s.a = PICK(kEdgeA, 30, 0xffff);
    s.x = PICK(kEdgeIndex, 40, 0xffff);
    s.y = PICK(kEdgeIndex, 40, 0xffff);
    int r = Below(100);
    s.s = r < 35 ? PICK(kEdgeS, 100, 0xffff)
          : r < 55 ? (uint16)((Rand() & 0xff00) | (Chance(50) ? 0x00 : Chance(50) ? 0x01 : 0xff))
                   : (uint16)Rand();
    r = Below(100);
    s.d = r < 40 ? (uint16)(Rand() & 0xff00) : r < 60 ? PICK(kEdgeD, 100, 0xffff) : (uint16)Rand();
    s.db = PICK(kEdgeBank, 30, 0xff);
    s.pb = PICK(kEdgeBank, 30, 0xff);
    s.pc = PICK(kEdgePc, 30, 0xffff);
    if (IsMove(op)) {
        r = Below(100);
        s.a = r < 70 ? Below(16) : r < 95 ? 16 + Below(300) : 0x1ff0 + Below(0x120);
        if (Chance(30)) s.x = 0xffff - Below(8);
        if (Chance(30)) s.y = 0xffff - Below(8);
    }
    if (mx & 1) {
        s.x &= 0xff;
        s.y &= 0xff;
    }
    if (g_clocks) {
        /* Keep the code out of work RAM, so that fetches cost the same in both. */
        if (s.pb == 0x7e || s.pb == 0x7f)
            s.pb = 0x80;
        if (!(s.pb & 0x40) && (s.pc < 0x2000 || s.pc > 0xfffc))
            s.pc = 0x8000 | (s.pc & 0x7ff0);
    }
    return s;
}

static int GenOperands(int op, uint8 p, uint8 *b) {
    int len = Length(op, p);
    uint16 v = 0;
    b[0] = op;
    switch (kOps[op].mode) {
    case IMM_M: case IMM_X: case IMM16: v = PICK(kEdgeImm, 40, 0xffff); break;
    case IMM8: v = Rand() & 0xff; break;
    case ABS: case ABX: case ABY: case IND: case IAX: case IAL: v = PICK(kEdgeAbs, 35, 0xffff); break;
    case ABL: case ALX:
        v = PICK(kEdgeAbs, 35, 0xffff);
        b[3] = PICK(kEdgeBank, 30, 0xff);
        break;
    case REL: case RLL: v = Rand(); break;
    case BM:
        v = Rand();
        if (Chance(30)) v = (v & 0xff) * 0x101;
        break;
    case IMP: break;
    default: v = PICK(kEdgeDp, 30, 0xff); break;
    }
    b[1] = v;
    b[2] = v >> 8;
    /* The reference clears Y on PEA $C2AE (a game hack): not the CPU. */
    if (op == 0xf4 && b[1] == 0xae && b[2] == 0xc2)
        b[1] ^= 1;
    return len;
}

/* Often point an indirect operand at an edge, so pointers cross pages and banks. */
static void PokePointer(int op, const State *s, const uint8 *b) {
    int mode = kOps[op].mode;
    uint32 bank = 0;
    uint16 at;
    switch (mode) {
    case IDP: case IDY: case IDL: case ILY: at = s->d + b[1]; break;
    case IDX: at = s->d + b[1] + s->x; break;
    case ISY: at = s->s + b[1]; break;
    case IND: case IAL: at = b[1] | b[2] << 8; break;
    case IAX: at = (b[1] | b[2] << 8) + s->x; bank = (uint32)s->pb << 16; break;
    default: return;
    }
    if (!Chance(50))
        return;
    uint16 ptr = PICK(kEdgePtr, 70, 0xffff);
    Poke(bank | at, ptr);
    Poke(bank | (uint16)(at + 1), ptr >> 8);
    if (mode == IDL || mode == ILY || mode == IAL)
        Poke(bank | (uint16)(at + 2), PICK(kEdgeBank, 60, 0xff));
}

/* Values that put a result on an edge: the carry or borrow boundary exactly, equal compares,
 * or an edge value. */
static uint16 EdgeValue(int op, const State *s, bool wide) {
    const char *n = kOps[op].name;
    uint16 m = wide ? 0xffff : 0xff;
    uint16 r = (!strcmp(n, "CPX") ? s->x : !strcmp(n, "CPY") ? s->y : s->a) & m;
    int c = s->p & RT_P_C;
    if (Chance(50)) {
        int k = Below(3);
        if (!strcmp(n, "ADC"))
            return (uint16)((k == 0 ? m + 1 - r - c : k == 1 ? m - r - c : m + 1 - r) & m);
        if (!strcmp(n, "SBC"))
            return (uint16)((k == 0 ? r - 1 + c : k == 1 ? r + c : r) & m);
        if (!strcmp(n, "CMP") || !strcmp(n, "CPX") || !strcmp(n, "CPY"))
            return (uint16)((r + k - 1) & m);
    }
    return PICK(kEdgeImm, 100, 0xffff) & m;
}

static bool ReadsData(int op) {
    static const char *const kNone[] = {"STA", "STX", "STY", "STZ", "JMP", "JML", "JSR", "JSL", "PEI"};
    switch (kOps[op].mode) {
    case IMP: case IMM8: case IMM16: case REL: case RLL: case BM: return false;
    }
    for (unsigned i = 0; i < sizeof(kNone) / sizeof(kNone[0]); i++)
        if (!strcmp(kOps[op].name, kNone[i]))
            return false;
    return true;
}

static bool XWidth(int op) {
    const char *n = kOps[op].name;
    return !strcmp(n, "CPX") || !strcmp(n, "CPY") || !strcmp(n, "LDX") || !strcmp(n, "LDY");
}

/* Give the data an instruction reads an edge value. For an immediate that's the operand;
 * otherwise a probe run of the reference says where the data is: the last reads it makes. */
static void TargetData(int op, const State *s, uint8 *b, int len) {
    bool wide = XWidth(op) ? !(s->p & RT_P_X) : !(s->p & RT_P_M);
    uint16 v = EdgeValue(op, s, wide);
    int mode = kOps[op].mode;
    if (mode == IMM_M || mode == IMM_X) {
        b[1] = v;
        b[2] = v >> 8;
        Poke((uint32)s->pb << 16 | (uint16)(s->pc + 1), b[1]);
        if (wide)
            Poke((uint32)s->pb << 16 | (uint16)(s->pc + 2), b[2]);
        return;
    }
    g_res = &g_scratch;
    ClearResult(&g_scratch);
    RefSetup(s);
    g_probe_n = 0;
    g_probe = true;
    interp816_runOpcode(g_ref_cpu);
    g_probe = false;
    CollectDiffs(NULL);
    uint32 data[64];
    int n = 0;
    for (int i = 0; i < g_probe_n; i++) {
        uint32 a = g_probe_reads[i];
        bool code = false;
        for (int j = 0; j < len; j++)
            code |= a == ((uint32)s->pb << 16 | (uint16)(s->pc + j));
        if (!code)
            data[n++] = a;
    }
    int w = wide ? 2 : 1;
    if (n < w)
        return;
    Poke(data[n - w], v);
    if (wide)
        Poke(data[n - 1], v >> 8);
}

/* Code goes in the two code pages, which are read-only and seen nowhere else. Otherwise an
 * instruction could write over its own operand, and the reference fetches some operands
 * later than the CPU does (JSL's bank after it pushes PB on the CPU, before in the reference). */
static void MapCode(const State *s, int len) {
    for (int i = 0; i < len; i++) {
        int pg = ((uint32)s->pb << 16 | (uint16)(s->pc + i)) >> RT_PAGE_BITS;
        SetPage(pg, CODE_PHYS + (pg & 7), -1);
    }
}

static void PlaceCode(const State *s, const uint8 *b, int len) {
    for (int i = 0; i < len; i++)
        Poke((uint32)s->pb << 16 | (uint16)(s->pc + i), b[i]);
}

/* JSR (abs,X): the CPU pushes the return address (cycles 3-4) before it reads the pointer
 * (cycles 7-8); the reference reads first. Its only I/O is those, so put its writes first. */
static void WritesFirst(Result *r, int from) {
    IoAccess tmp[8];
    int n = 0;
    if (r->nio - from > 8)
        return;
    for (int i = from; i < r->nio; i++)
        if (r->io[i].write)
            tmp[n++] = r->io[i];
    for (int i = from; i < r->nio; i++)
        if (!r->io[i].write)
            tmp[n++] = r->io[i];
    memcpy(r->io + from, tmp, sizeof(IoAccess) * n);
}

/* Where JSR (abs,X)'s pushes land on its own pointer, the CPU reads what it pushed and the
 * reference what was there before. */
static bool PushHits(uint16 sp, uint32 r) {
    for (int j = 0; j < 2; j++) {
        uint16 w = sp - j;
        int wp = g_vwrite[w >> RT_PAGE_BITS];
        if (wp >= 0 && g_vread[r >> RT_PAGE_BITS] == wp && (r & RT_PAGE_MASK) == (w & RT_PAGE_MASK))
            return true;
    }
    return false;
}

static bool PushHitsPointer(uint16 sp, uint8 pb, uint16 at) {
    return PushHits(sp, (uint32)pb << 16 | at) || PushHits(sp, (uint32)pb << 16 | (uint16)(at + 1));
}

static void ClockSample(int op, int mx) {
    ClockStat *c = &g_clock_stat[op][mx];
    int32 d = (int32)(g_core.clocks - g_ref.clocks);
    c->n++;
    c->core += g_core.clocks;
    c->model += g_ref.clocks;
    if (abs(d) > abs(c->worst))
        c->worst = d;
    if (abs(d) > 2)
        c->over++;
}

static void RunSingle(int64 index, int op, int mx) {
    g_test_kind = "single";
    g_test_index = index;
    Seed(g_seed, 1, index);
    g_io_salt = Rand();
    RandomMapping();
    State s = RandomState(op, mx);
    uint8 b[4] = {0};
    int len = GenOperands(op, s.p, b);
    MapCode(&s, len);
    if (op == 0xfc) {
        for (int i = 0; i < 2; i++) {
            uint32 r = (uint32)s.pb << 16 | (uint16)((b[1] | b[2] << 8) + s.x + i);
            if (PushHits(s.s, r))
                SetPage(r >> RT_PAGE_BITS, -1, -1);  /* a data page, as code pages aren't written */
        }
    }
    PokePointer(op, &s, b);
    PlaceCode(&s, b, len);
    if (ReadsData(op) && Chance(40))
        TargetData(op, &s, b, len);

    /* Reference: one opcode, or a whole block move. */
    g_res = &g_ref;
    ClearResult(&g_ref);
    RefSetup(&s);
    g_track = true;
    g_last_access = 0x1000000;
    int64 cycles = 0;
    do {
        cycles += interp816_runOpcode(g_ref_cpu);
        g_ref.steps++;
    } while (IsMove(op) && g_ref_cpu->pc == s.pc && g_ref_cpu->k == s.pb && g_ref.steps < MOVE_LIMIT);
    g_track = false;
    if (op == 0xfc)
        WritesFirst(&g_ref, 0);
    RefState(&g_ref.st);
    g_ref.clocks = cycles * 6 + 2 * (int64)g_ref.wram;
    CollectDiffs(&g_ref);

    /* Core: clocks = 1 runs one instruction in the exact build. A block move may take one
     * byte or all of them per run. */
    g_res = &g_core;
    ClearResult(&g_core);
    CoreSetup(&s, 1);
    int iter = 0;
    int kinds = 0;
    do {
        g_rt_cpu.clocks = 1;
        RtCpuRun();
        g_core.clocks += 1 - g_rt_cpu.clocks;
        iter++;
    } while (IsMove(op) && g_rt_cpu.pc == s.pc && g_rt_cpu.pb == s.pb && iter < MOVE_LIMIT);
    if (iter == MOVE_LIMIT)
        kinds |= K_HANG;
    g_core.steps = g_rt_cpu.instructions;
    CoreState(&g_core.st);
    /* STP is the end either way: the core stays on it, the reference goes past. */
    if (op == 0xdb && g_core.st.pc == s.pc)
        g_core.st.pc++;
    CollectDiffs(&g_core);
    g_res = &g_scratch;

    kinds |= Compare();
    if (op == 0x42) {
        uint32 after = (uint32)s.pb << 16 | (uint16)(s.pc + 2);
        if (g_core.ntraps != 1 || g_core.trap_num != b[1] || g_core.trap_pc != after)
            kinds |= K_TRAP;
    } else if (g_core.ntraps) {
        kinds |= K_TRAP;
    }
    if (!IsMove(op) && g_core.steps != 1)
        kinds |= K_COUNT;

    int cls = ClassOf(op, s.p);
    g_tests[op][mx]++;
    g_class_tests[cls]++;
    if (kinds)
        Fail(cls, op, op, mx, kinds, &s, b, len, op == 0x42 ? "WDM should call RtTrap with its operand, PC after it" : NULL);
    if (g_clocks)
        ClockSample(op, mx);
    UndoPokes();
}

/* ---- Interrupts ---- */

static const uint16 kVectors[] = {0xffea, 0xffee, 0xffe4, 0xffe6, 0xffe8};

/* The documented native sequence, for vectors the reference has no path for. */
static void DocInterrupt(uint16 vector) {
    Interp816 *c = g_ref_cpu;
    uint8 p = interp816_getFlags(c);
    RefWrite(NULL, c->sp--, c->k);
    RefWrite(NULL, c->sp--, c->pc >> 8);
    RefWrite(NULL, c->sp--, c->pc & 0xff);
    RefWrite(NULL, c->sp--, p);
    c->i = true;
    c->d = false;
    c->k = 0;
    uint8 low = RefRead(NULL, vector);  /* first, as the CPU does */
    c->pc = low | RefRead(NULL, (uint16)(vector + 1)) << 8;
}

static void RunInterrupt(int64 index) {
    g_test_kind = "int";
    g_test_index = index;
    Seed(g_seed, 2, index);
    g_io_salt = Rand();
    RandomMapping();
    uint16 vector = kVectors[index % 5];
    State s = RandomState(0xea, Below(4));
    if (vector == 0xffee)
        s.p &= ~RT_P_I;  /* the reference only takes an IRQ with I clear */
    if (Chance(50)) {
        uint16 v = PICK(kEdgePc, 50, 0xffff);
        Poke(vector, v);
        Poke(vector + 1, v >> 8);
    }

    g_res = &g_ref;
    ClearResult(&g_ref);
    RefSetup(&s);
    if (vector == 0xffea || vector == 0xffee) {
        g_ref_cpu->nmiWanted = vector == 0xffea;
        g_ref_cpu->irqWanted = vector == 0xffee;
        interp816_runOpcode(g_ref_cpu);
    } else {
        DocInterrupt(vector);
    }
    RefState(&g_ref.st);
    CollectDiffs(&g_ref);

    g_res = &g_core;
    ClearResult(&g_core);
    CoreSetup(&s, 1000);
    RtCpuInterrupt(vector);
    CoreState(&g_core.st);
    CollectDiffs(&g_core);
    g_res = &g_scratch;

    int kinds = Compare();
    if (g_core.ntraps)
        kinds |= K_TRAP;
    g_class_tests[C_INT]++;
    if (kinds) {
        char text[96];
        snprintf(text, sizeof(text), "RtCpuInterrupt($%04X) against %s", vector,
                 vector == 0xffea ? "the reference's NMI" : vector == 0xffee ? "the reference's IRQ"
                                                                          : "the documented sequence");
        Fail(C_INT, (int)(index % 5), -1, -1, kinds, &s, NULL, 0, text);
    }
    UndoPokes();
}

/* ---- Programs ---- */

static uint8 g_code_bank[2];
static int g_code_page;           /* code is in pages g_code_page and the next, in both banks */
static uint32 g_mark[2 * PAGE];   /* == g_mark_gen where code has been put */
static uint32 g_mark_gen;
static uint64 g_discarded;

static int CodePos(uint8 bank, uint16 pc) {
    if (bank != g_code_bank[0] && bank != g_code_bank[1])
        return -1;
    int pg = pc >> RT_PAGE_BITS;
    if (pg == g_code_page)
        return pc & RT_PAGE_MASK;
    if (pg == ((g_code_page + 1) & 7))
        return PAGE + (pc & RT_PAGE_MASK);
    return -1;
}

static uint16 PosPc(int pos) {
    int pg = pos < PAGE ? g_code_page : (g_code_page + 1) & 7;
    return (uint16)(pg << RT_PAGE_BITS | (pos & RT_PAGE_MASK));
}

static bool SpanFree(uint8 bank, uint16 pc, int len) {
    for (int i = 0; i < len; i++) {
        int pos = CodePos(bank, pc + i);
        if (pos < 0 || g_mark[pos] == g_mark_gen)
            return false;
    }
    return true;
}

/* An unused place in the code pages with room after it. */
static int FreeTarget(void) {
    for (int t = 0; t < 20; t++) {
        int pos = Below(2 * PAGE);
        uint16 pc = PosPc(pos);
        if (SpanFree(g_code_bank[0], pc, 16))
            return pos;
    }
    return -1;
}

/* Data can go here: not a code page. */
static bool DataOk(uint32 a) {
    int pg = g_vread[(a & 0xffffff) >> RT_PAGE_BITS];
    return pg < NDATA;
}

static bool PokeWord(uint32 bank, uint16 at, uint16 v, int n, uint8 third) {
    for (int i = 0; i < n; i++)
        if (!DataOk(bank | (uint16)(at + i)))
            return false;
    Poke(bank | at, v);
    if (n > 1) Poke(bank | (uint16)(at + 1), v >> 8);
    if (n > 2) Poke(bank | (uint16)(at + 2), third);
    return true;
}

static int PickMultiOp(int depth) {
    static const uint8 kFavour[] = {0xc2, 0xe2, 0x28, 0x08, 0x08, 0xeb, 0x18, 0x38, 0xf8, 0xd8};
    for (;;) {
        if (depth > 0 && Chance(8))
            return Chance(50) ? 0x60 : 0x6b;
        if (Chance(20))
            return kFavour[Below(sizeof(kFavour))];
        int op = Below(256);
        if (op == 0x00 || op == 0x02 || op == 0x42 || op == 0xcb || op == 0xdb || op == 0xfb)
            continue;
        if (op == 0xf8 && Chance(70))
            continue;  /* keep most programs out of decimal mode */
        return op;
    }
}

/* Put an instruction at the reference's PC. */
static bool GenerateAt(int *depth, int *op_out) {
    Interp816 *c = g_ref_cpu;
    uint8 p = interp816_getFlags(c);
    for (int tries = 0; tries < 40; tries++) {
        int op = PickMultiOp(*depth);
        uint8 b[4] = {0};
        int len = GenOperands(op, p, b);
        if (!SpanFree(c->k, c->pc, len))
            continue;
        uint16 next = c->pc + len;
        int pos;
        uint16 t, at;
        switch (op) {
        case 0x10: case 0x30: case 0x50: case 0x70: case 0x90: case 0xb0: case 0xd0: case 0xf0: case 0x80:
            b[1] = Below(40);
            break;
        case 0x82:
            t = Below(300);
            b[1] = t;
            b[2] = t >> 8;
            break;
        case 0x4c: case 0x20: case 0x5c: case 0x22:
            if ((pos = FreeTarget()) < 0)
                continue;
            t = PosPc(pos);
            b[1] = t;
            b[2] = t >> 8;
            b[3] = g_code_bank[Below(2)];
            break;
        case 0x6c: case 0xdc:
            if ((pos = FreeTarget()) < 0)
                continue;
            t = PosPc(pos);
            at = b[1] | b[2] << 8;
            if (!PokeWord(0, at, t, op == 0xdc ? 3 : 2, g_code_bank[Below(2)]))
                continue;
            break;
        case 0x7c: case 0xfc:
            if ((pos = FreeTarget()) < 0)
                continue;
            t = PosPc(pos);
            at = (b[1] | b[2] << 8) + c->x;
            if (op == 0xfc && PushHitsPointer(c->sp, c->k, at))
                continue;
            if (!PokeWord((uint32)c->k << 16, at, t, 2, 0))
                continue;
            break;
        case 0x60: case 0x6b: case 0x40:
            if (op == 0x40 || *depth == 0 || Chance(30)) {
                if ((pos = FreeTarget()) < 0)
                    continue;
                t = PosPc(pos);
                uint8 bank = g_code_bank[Below(2)];
                uint8 p = Rand() & (Chance(80) ? ~RT_P_D : 0xff);
                bool ok = op == 0x40 ? DataOk((uint16)(c->sp + 1)) && Poke((uint16)(c->sp + 1), p) &&
                                           PokeWord(0, c->sp + 2, t, 3, bank)
                                     : PokeWord(0, c->sp + 1, t - 1, op == 0x6b ? 3 : 2, bank);
                if (!ok)
                    continue;
            }
            break;
        case 0x44: case 0x54:
            if (c->a > 64)
                continue;
            break;
        case 0xe2:
            if (Chance(80))
                b[1] &= ~RT_P_D;  /* most programs stay out of decimal mode */
            break;
        case 0x28: {
            uint16 top = c->sp + 1;
            if (Chance(80) && DataOk(top) && !Poke(top, Peek(top) & ~RT_P_D))
                continue;
            break;
        }
        }
        for (int i = 0; i < len; i++) {
            Poke((uint32)c->k << 16 | (uint16)(c->pc + i), b[i]);
            g_mark[CodePos(c->k, c->pc + i)] = g_mark_gen;
        }
        (void)next;
        if (op == 0x20 || op == 0x22 || op == 0xfc)
            (*depth)++;
        else if ((op == 0x60 || op == 0x6b) && *depth > 0)
            (*depth)--;
        *op_out = op;
        return true;
    }
    return false;
}

static bool PlaceStop(uint8 bank, uint16 pc) {
    static const uint8 kStop[4] = {0x42, 0xff, 0x80, 0xfe};
    if (!SpanFree(bank, pc, 4))
        return false;
    for (int i = 0; i < 4; i++) {
        Poke((uint32)bank << 16 | (uint16)(pc + i), kStop[i]);
        g_mark[CodePos(bank, pc + i)] = g_mark_gen;
    }
    return true;
}

static void RunProgram(int64 index) {
    g_test_kind = "multi";
    g_test_index = index;
    Seed(g_seed, 3, index);
    g_io_salt = Rand();
    RandomMapping();
    g_mark_gen++;

    /* Two read-only code pages, seen in two banks. */
    g_code_bank[0] = Rand();
    do g_code_bank[1] = Rand(); while (g_code_bank[1] == g_code_bank[0]);
#ifdef RT_CPU_EXACT
    g_code_page = Below(8);
#else
    g_code_page = Below(7);  /* not over a bank's end, which rt_cpu.c says it doesn't do */
#endif
    for (int b = 0; b < 2; b++)
        for (int k = 0; k < 2; k++)
            SetPage(g_code_bank[b] << 3 | ((g_code_page + k) & 7), CODE_PHYS + ((g_code_page + k) & 7), -1);

    State s = RandomState(0xea, Below(4));
    s.p &= ~RT_P_D;
    if (Chance(5)) s.p |= RT_P_D;
    s.pb = g_code_bank[0];
    int start = Chance(20) ? PAGE - Below(6) : Chance(20) && g_code_page == 7 ? 2 * PAGE - Below(6) : Below(2 * PAGE - 64);
    s.pc = PosPc(start);

    /* Generate by running the reference, putting each instruction where its PC is. */
    g_res = &g_scratch;
    ClearResult(&g_scratch);
    RefSetup(&s);
    /* Where each instruction ran, with its M and X, which the second run must follow. */
    uint32 trace[200];
    int target = 1 + Below(50), n = 0, depth = 0;
    bool decimal = false, ok = false, moves = false;
    uint8 stop_bank = 0;
    uint16 stop_pc = 0;
    for (int steps = 0; steps < 200; steps++) {
        Interp816 *c = g_ref_cpu;
        int pos = CodePos(c->k, c->pc);
        if (pos < 0)
            break;
        if (n >= target && PlaceStop(c->k, c->pc)) {
            stop_bank = c->k;
            stop_pc = c->pc;
            ok = true;
            break;
        }
        int op;
        if (g_mark[pos] == g_mark_gen)
            op = Peek((uint32)c->k << 16 | c->pc);
        else if (!GenerateAt(&depth, &op))
            break;
        trace[n] = (uint32)c->k << 24 | (uint32)c->pc << 8 | (interp816_getFlags(c) & (RT_P_M | RT_P_X));
        interp816_runOpcode(c);
        n++;
    }
    CollectDiffs(NULL);
    if (!ok) {
        g_discarded++;
        UndoPokes();
        return;
    }

    /* Run it again from the start: that run is what's compared. */
    g_res = &g_ref;
    ClearResult(&g_ref);
    RefSetup(&s);
    g_track = true;
    g_last_access = 0x1000000;
    bool reached = false;
    for (int steps = 0; steps <= n; steps++) {
        Interp816 *c = g_ref_cpu;
        if (steps == n) {
            reached = c->k == stop_bank && c->pc == stop_pc;
            break;
        }
        uint32 at = (uint32)c->k << 24 | (uint32)c->pc << 8 | (interp816_getFlags(c) & (RT_P_M | RT_P_X));
        if (at != trace[steps])
            break;
        uint8 op = Peek((uint32)c->k << 16 | c->pc);
        if (IsAdcSbc(op) && c->d)
            decimal = true;
        if (IsMove(op))
            moves = true;
        int from = g_ref.nio;
        interp816_runOpcode(c);
        if (op == 0xfc)
            WritesFirst(&g_ref, from);
        g_ref.steps++;
    }
    g_track = false;
    if (!reached) {
        CollectDiffs(NULL);
        g_discarded++;
        UndoPokes();
        return;
    }
    g_ref_cpu->pc += 2;  /* the WDM */
    RefState(&g_ref.st);
    CollectDiffs(&g_ref);

    g_res = &g_core;
    ClearResult(&g_core);
    CoreSetup(&s, MULTI_CLOCKS);
    g_multi = true;
    RtCpuRun();
    g_multi = false;
    g_core.steps = g_rt_cpu.instructions;
    CoreState(&g_core.st);
    CollectDiffs(&g_core);
    g_res = &g_scratch;

    int kinds = Compare();
    if (g_core.ntraps != 1 || g_core.trap_num != 0xff)
        kinds |= K_TRAP;
    uint32 expect = g_ref.steps + 1;  /* and the WDM, after which the clock is looked at */
    if (!moves && g_core.steps != expect)
        kinds |= K_COUNT;
    int cls = decimal ? C_MULTI_DEC : C_MULTI;
    g_class_tests[cls]++;
    if (kinds) {
        char text[160];
        snprintf(text, sizeof(text), "a program of %u instructions from %02X:%04X, stop at %02X:%04X",
                 g_ref.steps, s.pb, s.pc, stop_bank, stop_pc);
        if (Fail(cls, 0, -1, -1, kinds, &s, NULL, 0, text)) {
            /* List the program as the reference ran it. */
            RefSetup(&s);
            g_res = &g_scratch;
            for (uint32 i = 0; i < g_ref.steps; i++) {
                Interp816 *c = g_ref_cpu;
                uint8 op = Peek((uint32)c->k << 16 | c->pc);
                uint8 p = interp816_getFlags(c);
                int len = Length(op, p);
                printf("    %02X:%04X", c->k, c->pc);
                for (int j = 0; j < 4; j++)
                    if (j < len)
                        printf(" %02X", Peek((uint32)c->k << 16 | (uint16)(c->pc + j)));
                    else
                        printf("   ");
                char f[9];
                FlagText(p, f);
                printf("  %s %-8s A=%04X X=%04X Y=%04X S=%04X D=%04X DB=%02X P=%s\n", kOps[op].name,
                       kModeText[kOps[op].mode], c->a, c->x, c->y, c->sp, c->dp, c->db, f);
                interp816_runOpcode(c);
            }
            CollectDiffs(NULL);
        }
    }
    UndoPokes();
}

/* ---- Main ---- */

static void Usage(void) {
    printf("usage: %s [options]\n"
           "  --seed N        random seed (default: from the time; printed)\n"
           "  --count N       single tests per opcode and M/X (default 300)\n"
           "  --programs N    multi-instruction programs (default 20000)\n"
           "  --max-fail N    stop after N opcodes have failed (default 20, 0: never)\n"
           "  --op XX         single tests of one opcode only (hex)\n"
           "  --only KIND     single, int or multi\n"
           "  --test K        one test only (with --only and --seed, as printed)\n"
           "  --clocks        print clocks used against the cost model, per opcode and M/X\n"
           "  --verbose       print every failure, not the first per opcode\n",
           g_prog);
}

static void PrintClocks(void) {
    printf("\nclocks per instruction: core / model (cycles x 6 + 2 per work RAM byte), mean over tests;"
           " '!' marks a test more than 2 apart, with the worst difference\n");
    printf("op mnem mode     %-22s %-22s %-22s %-22s\n", "M0 X0", "M0 X1", "M1 X0", "M1 X1");
    int flagged = 0;
    for (int op = 0; op < 256; op++) {
        printf("%02X %s  %-8s", op, kOps[op].name, kModeText[kOps[op].mode]);
        for (int mx = 0; mx < 4; mx++) {
            ClockStat *c = &g_clock_stat[op][mx];
            char cell[40];
            if (!c->n)
                snprintf(cell, sizeof(cell), "-");
            else
                snprintf(cell, sizeof(cell), "%5.1f/%5.1f%s", (double)c->core / c->n,
                         (double)c->model / c->n, c->over ? "!" : "");
            if (c->over) {
                char w[16];
                snprintf(w, sizeof(w), " %+d", c->worst);
                strncat(cell, w, sizeof(cell) - strlen(cell) - 1);
                flagged++;
            }
            printf(" %-22s", cell);
        }
        printf("\n");
    }
    printf("%d opcode/M/X combinations differ by more than 2 clocks somewhere\n", flagged);
}

int main(int argc, char **argv) {
    g_prog = argv[0];
    g_seed = (uint64)time(NULL) ^ ((uint64)getpid() << 32);
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--seed") && v) g_seed = strtoull(v, NULL, 0), i++;
        else if (!strcmp(a, "--count") && v) g_count = atoi(v), i++;
        else if (!strcmp(a, "--programs") && v) g_programs = atoi(v), i++;
        else if (!strcmp(a, "--max-fail") && v) g_max_fail = atoi(v), i++;
        else if (!strcmp(a, "--op") && v) g_only_op = (int)strtol(v, NULL, 16), i++;
        else if (!strcmp(a, "--only") && v) g_only = v, i++;
        else if (!strcmp(a, "--test") && v) g_only_test = atoll(v), i++;
        else if (!strcmp(a, "--clocks")) g_clocks = true;
        else if (!strcmp(a, "--verbose")) g_verbose = true;
        else {
            Usage();
            return 2;
        }
    }
    signal(SIGALRM, OnSignal);
    signal(SIGSEGV, OnSignal);
    signal(SIGBUS, OnSignal);
    signal(SIGFPE, OnSignal);

    /* Each data page is its own allocation, so an access past one is caught by the sanitizer. */
    Seed(g_seed, 0, 0);
    uint8 *code = malloc(8 * PAGE);
    for (int p = 0; p < NPHYS; p++) {
        g_phys[p] = p >= CODE_PHYS ? code + (p - CODE_PHYS) * PAGE : malloc(PAGE);
        g_gold[p] = malloc(PAGE);
        for (int o = 0; o < PAGE; o++)
            g_phys[p][o] = g_gold[p][o] = Rand();
    }
    g_ref_cpu = interp816_init(NULL, RefRead, RefWrite);
    interp816_set_brk_hook_enabled(g_ref_cpu, false);

    printf("%s (%s build): seed %llu\n", g_prog, BUILD_NAME, (unsigned long long)g_seed);
    fflush(stdout);
    clock_t t0 = clock();

#ifdef RT_CPU_EXACT
    bool do_single = !g_only || !strcmp(g_only, "single");
#else
    bool do_single = false;
    if (g_only && !strcmp(g_only, "single"))
        printf("single tests need the RT_CPU_EXACT build\n");
#endif
    bool do_int = !g_only || !strcmp(g_only, "int");
    bool do_multi = !g_only || !strcmp(g_only, "multi");
    uint32 single = 0, ints = 0, programs = 0;

    if (do_single) {
        for (int64 round = 0; round < g_count && !g_stop; round++) {
            alarm(20);
            for (int op = 0; op < 256 && !g_stop; op++) {
                if (g_only_op >= 0 && op != g_only_op)
                    continue;
                for (int mx = 0; mx < 4; mx++) {
                    int64 index = (round * 256 + op) * 4 + mx;
                    if (g_only_test >= 0 && index != g_only_test)
                        continue;
                    RunSingle(index, op, mx);
                    single++;
                }
            }
            if (g_only_test >= 0 && g_only_test < (round + 1) * 1024)
                break;
        }
    }
    if (do_int && g_only_op < 0) {
        int64 n = g_count * 4;
        for (int64 i = 0; i < n && !g_stop; i++) {
            if (g_only_test >= 0 && i != g_only_test)
                continue;
            if (!(i & 255))
                alarm(20);
            RunInterrupt(i);
            ints++;
        }
    }
    if (do_multi && g_only_op < 0 && !g_clocks) {
        for (int64 i = 0; i < g_programs && !g_stop; i++) {
            if (g_only_test >= 0 && i != g_only_test)
                continue;
            if (!(i & 255))
                alarm(20);
            RunProgram(i);
            programs++;
        }
    }
    alarm(0);

    if (g_clocks)
        PrintClocks();

    uint32 failed = 0;
    printf("\n%u single tests, %u interrupts, %u programs run (%llu more discarded) in %.1f s\n", single,
           ints, programs - (uint32)g_discarded, (unsigned long long)g_discarded,
           (double)(clock() - t0) / CLOCKS_PER_SEC);
    for (int c = 0; c < NCLASS; c++) {
        if (!g_class_tests[c])
            continue;
        printf("  %-24s %8u run, %6u failed\n", kClassName[c], g_class_tests[c], g_class_fails[c]);
        failed += g_class_fails[c];
    }
    if (single) {
        bool header = false;
        for (int op = 0; op < 256; op++) {
            uint32 f = g_fails[op][0] + g_fails[op][1] + g_fails[op][2] + g_fails[op][3];
            if (!f)
                continue;
            if (!header)
                printf("failing opcodes (failed/run for M0X0 M0X1 M1X0 M1X1):\n");
            header = true;
            printf("  %02X %s %-8s", op, kOps[op].name, kModeText[kOps[op].mode]);
            for (int mx = 0; mx < 4; mx++)
                printf(" %4u/%-4u", g_fails[op][mx], g_tests[op][mx]);
            printf("\n");
        }
        printf("edges the reference's accesses went through:");
        for (int e = 0; e < NEDGE; e++)
            printf("%s %s %llu", e ? "," : "", kEdgeName[e], (unsigned long long)g_edges[e]);
        printf("\n");
    }
    if (g_stop)
        printf("stopped after %d failing opcodes (--max-fail)\n", g_distinct_normal);
    printf(failed ? "FAILED\n" : "all passed\n");
    return failed ? 1 : 0;
}
