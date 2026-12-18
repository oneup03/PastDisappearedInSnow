/* The console around the 65816: memory map, the beam's timing, DMA, and the few registers this
 * game touches. Every access it makes is in bank $C0 and known, so this holds what those need and
 * no more. There's no sound CPU: only its side of the handshake.
 *
 * Time is in master clocks from the start of vertical blanking (line 225), where each field
 * starts here. A line has 1,364, but the memory takes 40 of them to refresh itself with the CPU
 * stopped, so here a line is what the CPU gets. The CPU runs to the next thing that can interrupt it: the raster IRQ the game has
 * set, or the end of the field. */
#include "rt.h"

#include <stdio.h>
#include <string.h>

#include "art.h"
#include "audio.h"
#include "audio_pack.h"
#include "bsx_wram.h"
#include "common_rtl.h"
#include "cpu_state.h"
#include "endings.h"
#include "game_sound_player.h"
#include "host_paths.h"
#include "pacing.h"
#include "rt_cpu.h"
#include "rt_game.h"
#include "session.h"
#include "snes/snes.h"
#include "text.h"
#include "title.h"

enum {
    LINE_CLOCKS = 1364 - 40,
    FIELD_LINES = 262,
    FIELD_CLOCKS = LINE_CLOCKS * FIELD_LINES,
    VBLANK_LINE = 225,
    HBLANK_START = 1096 - 40,  /* clocks into a line, after its refresh */
    DMA_BYTE_CLOCKS = 8,
    /* An IRQ that came while the CPU was shutting them out is looked at again this soon. */
    MASKED_IRQ_CLOCKS = 400,
    VECTOR_NMI = 0xFFEA,
    VECTOR_IRQ = 0xFFEE,
    VECTOR_RESET = 0xFFFC,
    /* The art rules look for pictures that hold still, for 8 frames. Past that nothing can
     * change for them until the game changes the picture. */
    ART_SETTLE_FRAMES = 12,
};

uint8 g_ram[RT_RAM_SIZE] __attribute__((aligned(32)));
static uint8 g_sram[RT_SRAM_SIZE];
uint8 *g_rom_image;

static Ppu g_the_ppu;
Ppu *g_ppu = &g_the_ppu;
static Snes g_the_snes = {.disableRender = true};
Snes *g_snes = &g_the_snes;

CpuState g_cpu = {.ram = g_ram};

static RtStats g_stats;
static char g_data_dir[256] = ".";
static int g_part = -1;

/* ---- time --------------------------------------------------------------------- */

static int32 g_target;   /* where in the field the CPU is running to */
static int32 g_latched;  /* the field up to here has been checked for the raster IRQ */
static int32 g_over;     /* how far the last field's CPU ran into this one */
static uint8 g_nmitimen;
static uint16 g_htime, g_vtime;
static bool g_irq, g_nmi_flag;

static int32 Now(void) { return g_target - g_rt_cpu.clocks; }
static int LineNow(void) { return (int)(Now() / LINE_CLOCKS + VBLANK_LINE) % FIELD_LINES; }

/* Where in the field the raster IRQ comes, or -1. The game only uses the line. */
static int32 IrqAt(void) {
    if (!(g_nmitimen & 0x20) || g_vtime >= FIELD_LINES)
        return -1;
    int32 line = (g_vtime + FIELD_LINES - VBLANK_LINE) % FIELD_LINES;
    return line * LINE_CLOCKS + (g_nmitimen & 0x10 ? g_htime * 4 : 0);
}

static void LatchIrq(int32 now) {
    int32 at = IrqAt();
    if (at >= g_latched && at < now)
        g_irq = true;
    g_latched = now;
}

static int32 NextStop(int32 now) {
    int32 stop = FIELD_CLOCKS, at = IrqAt();
    if (g_irq)
        stop = now + MASKED_IRQ_CLOCKS;
    else if (at >= now)
        stop = at + 1;
    return stop < FIELD_CLOCKS ? stop : FIELD_CLOCKS;
}

/* The game has changed when it wants its IRQ, while the CPU runs. */
static void Retime(void) {
    int32 now = Now();
    g_target = NextStop(now);
    g_rt_cpu.clocks = g_target - now;
}

/* ---- the picture chip ----------------------------------------------------------- */

static uint16 g_vram_address;
static uint8 g_vmain, g_scroll_latch, g_cgram_latch, g_oam_latch;
static uint16 g_cgram_index, g_oam_index;  /* in bytes */
static bool g_vram_changed, g_cgram_changed;  /* to something else, since the last frame */
static unsigned g_picture_changes;            /* the same, since picture.c last asked */

/* Bands, as they come. A write during line L shows from the next line, which is row L. */
enum { ROWS = 224 };
static RtBand g_bands[RT_MAX_BANDS];
static int g_band_count, g_open_row;

static void CloseBand(int row) {
    if (g_open_row < ROWS && row > g_open_row) {
        /* (too many: the last one stretches, with the latest registers) */
        RtBand *band = &g_bands[g_band_count < RT_MAX_BANDS ? g_band_count++ : RT_MAX_BANDS - 1];
        band->row = g_open_row;
        band->regs = g_the_ppu.regs;
        g_open_row = row;
    }
}

const RtBand *RtBands(int *count) {
    *count = g_band_count;
    return g_bands;
}

unsigned RtPictureChanges(void) {
    unsigned changes = g_picture_changes;
    g_picture_changes = 0;
    return changes;
}

static void VramStep(void) {
    static const uint8 kSteps[4] = {1, 32, 128, 128};
    g_vram_address = (uint16)(g_vram_address + kSteps[g_vmain & 3]);
}

static void VramWrite(bool high, uint8 value) {
    uint16 *word = &g_the_ppu.vram[g_vram_address & 0x7FFF], was = *word;
    *word = high ? (uint16)((*word & 0x00FF) | value << 8) : (uint16)((*word & 0xFF00) | value);
    g_vram_changed |= *word != was;
    if (high == (g_vmain >> 7))
        VramStep();
}

static void CgramWrite(uint8 value) {
    if (g_cgram_index & 1) {
        uint16 *colour = &g_the_ppu.cgram[g_cgram_index >> 1 & 0xFF], was = *colour;
        *colour = (uint16)((value & 0x7F) << 8 | g_cgram_latch);
        g_cgram_changed |= *colour != was;
    } else {
        g_cgram_latch = value;
    }
    g_cgram_index++;
}

static void OamWrite(uint8 value) {
    uint32 at = g_oam_index & 0x3FF;
    if (at >= 0x200) {
        g_the_ppu.oam[0x200 | (at & 0x1F)] = value;
    } else if (at & 1) {
        g_the_ppu.oam[at - 1] = g_oam_latch;
        g_the_ppu.oam[at] = value;
    } else {
        g_oam_latch = value;
    }
    g_oam_index++;
}

static void ScrollWrite(uint16 *scroll, uint8 value, bool horizontal) {
    *scroll = horizontal ? (uint16)((value << 8 | (g_scroll_latch & ~7) | (*scroll >> 8 & 7)) & 0x3FF)
                         : (uint16)((value << 8 | g_scroll_latch) & 0x3FF);
    g_scroll_latch = value;
}

static void PpuWrite(uint8 reg, uint8 value) {
    Ppu *ppu = &g_the_ppu;
    if ((reg < 0x15 || reg > 0x22) && (reg < 0x02 || reg > 0x04)) {
        int line = LineNow();
        if (line < VBLANK_LINE)
            CloseBand(line);
    }
    switch (reg) {
    case 0x00: ppu->inidisp = value; break;
    case 0x01: ppu->obsel = value; break;
    case 0x02: g_oam_index = (uint16)((g_oam_index & 0x200) | value << 1); break;
    case 0x03: g_oam_index = (uint16)((g_oam_index & 0x1FE) | (value & 1) << 9); break;
    case 0x04: OamWrite(value); break;
    case 0x05: ppu->bgmode = value; break;
    case 0x06: ppu->mosaic = value; break;
    case 0x07: case 0x08: case 0x09: case 0x0A: ppu->bgXsc[reg - 0x07] = value; break;
    case 0x0B: ppu->bgTileAdr = (uint16)((ppu->bgTileAdr & 0xFF00) | value); break;
    case 0x0C: ppu->bgTileAdr = (uint16)((ppu->bgTileAdr & 0x00FF) | value << 8); break;
    case 0x0D: case 0x0F: case 0x11: case 0x13: ScrollWrite(&ppu->hScroll[(reg - 0x0D) >> 1], value, true); break;
    case 0x0E: case 0x10: case 0x12: case 0x14: ScrollWrite(&ppu->vScroll[(reg - 0x0E) >> 1], value, false); break;
    case 0x15: g_vmain = value; break;
    case 0x16: g_vram_address = (uint16)((g_vram_address & 0xFF00) | value); break;
    case 0x17: g_vram_address = (uint16)((g_vram_address & 0x00FF) | value << 8); break;
    case 0x18: VramWrite(false, value); break;
    case 0x19: VramWrite(true, value); break;
    case 0x21: g_cgram_index = (uint16)(value << 1); break;
    case 0x22: CgramWrite(value); break;
    case 0x23: case 0x24: case 0x25:
        ppu->windowsel = (ppu->windowsel & ~(0xFFu << (reg - 0x23) * 8)) | (uint32)value << (reg - 0x23) * 8;
        break;
    case 0x26: ppu->window1left = value; break;
    case 0x27: ppu->window1right = value; break;
    case 0x28: ppu->window2left = value; break;
    case 0x29: ppu->window2right = value; break;
    case 0x2A: ppu->wbgobjlog = (uint16)((ppu->wbgobjlog & 0xFF00) | value); break;
    case 0x2B: ppu->wbgobjlog = (uint16)((ppu->wbgobjlog & 0x00FF) | value << 8); break;
    case 0x2C: case 0x2D: ppu->screenEnabled[reg - 0x2C] = value; break;
    case 0x2E: case 0x2F: ppu->screenWindowed[reg - 0x2E] = value; break;
    case 0x30: ppu->cgwsel = value; break;
    case 0x31: ppu->cgadsub = value; break;
    case 0x32:
        for (int c = 0; c < 3; c++) {
            if (value & 0x20 << c)
                ppu->fixedColor = (uint16)((ppu->fixedColor & ~(31 << c * 5)) | (value & 31) << c * 5);
        }
        break;
    case 0x33: ppu->setini = value; break;
    default: break;
    }
}

/* ---- the sound CPU's side ------------------------------------------------------- */

/* READY says $BBAA and waits for a program. RECEIVING answers every byte's number with itself:
 * the bytes of a block are numbered from 0, so any other number starts a block, and one with 0 in
 * port 1 means there are no more and runs the program. RUNNING is the game's driver: $FE or $FD
 * asks it for the second bank of sounds, and port 3 says which of the two requests, music (port 0)
 * and effect (port 1), it has taken. */
enum { APU_READY, APU_RECEIVING, APU_RUNNING };
static uint8 g_apu;  /* one of those; a state holds it, so it's the same size everywhere */
static uint8 g_apu_port[4], g_apu_next;
static bool g_second_bank;

static uint8 ApuRead(int port) {
    if (g_apu == APU_READY && port < 2)
        return port ? 0xBB : 0xAA;
    if (g_apu == APU_RUNNING && port == 3)
        return (uint8)((g_apu_port[0] ? 0x01 : 0) | (g_apu_port[1] ? 0x10 : 0));
    return g_apu_port[port];
}

static void ApuWrite(int port, uint8 value) {
    const uint8 was = g_apu_port[port];
    g_apu_port[port] = value;
    if (g_apu == APU_RUNNING && port < 2 && value && value != was && value != 0xFE && value != 0xFD)
        GameSoundAsk(port == 0, value);
    if (port != 0)
        return;
    if (g_apu == APU_RUNNING) {
        if (value == 0xFE || value == 0xFD)
            g_apu = APU_READY;
        if (value == 0xFD) {
            g_second_bank = true;
            GameSoundsBank(true);
        }
    } else if (g_apu == APU_RECEIVING && value == g_apu_next) {
        g_apu_next++;
    } else if (g_apu == APU_RECEIVING || value != 0xFE) {
        g_apu = g_apu_port[1] ? APU_RECEIVING : APU_RUNNING;
        g_apu_next = 0;
    }
}

/* ---- DMA ------------------------------------------------------------------------ */

static uint8 g_dma[8][16];
static uint32 g_wram_port;

static void BusBWrite(uint8 reg, uint8 value) {
    if (reg < 0x40) {
        PpuWrite(reg, value);
    } else if (reg < 0x80) {
        ApuWrite(reg & 3, value);
    } else if (reg == 0x80) {
        g_ram[g_wram_port] = value;
        g_wram_port = (g_wram_port + 1) & (RT_RAM_SIZE - 1);
    } else if (reg == 0x81) {
        g_wram_port = (g_wram_port & 0x1FF00) | value;
    } else if (reg == 0x82) {
        g_wram_port = (g_wram_port & 0x100FF) | (uint32)value << 8;
    } else if (reg == 0x83) {
        g_wram_port = (g_wram_port & 0x0FFFF) | (uint32)(value & 1) << 16;
    }
}

/* The game sends its whole palette and sprite table every frame, changed or not. These take what
 * they can of a plain run at once, and say how much; 0 means a byte at a time. */
static uint32 DmaPalette(const uint8 *from, uint32 count) {
    uint32 room = 0x200 - (g_cgram_index & 0x1FF);
    count = (count < room ? count : room) & ~1u;
    if (g_cgram_index & 1)
        return 0;
    uint16 *colour = &g_the_ppu.cgram[g_cgram_index >> 1 & 0xFF];
    uint32 changed = 0;
    for (uint32 i = 0; i < count; i += 2, colour++) {
        uint16 value = (uint16)(from[i] | (from[i + 1] & 0x7F) << 8);
        changed |= (uint32)(*colour ^ value);
        *colour = value;
    }
    g_cgram_changed |= changed != 0;
    g_cgram_index = (uint16)(g_cgram_index + count);
    return count;
}

static uint32 DmaSprites(const uint8 *from, uint32 count) {
    uint32 at = g_oam_index & 0x3FF;
    if (at >= 0x200 || (at & 1))
        return 0;
    uint32 room = 0x200 - at;
    count = (count < room ? count : room) & ~1u;
    if (count) {
        memcpy(g_the_ppu.oam + at, from, count);
        g_oam_latch = from[count - 2];
        g_oam_index = (uint16)(g_oam_index + count);
    }
    return count;
}

static void RunDma(uint8 *ch) {
    static const uint8 kOffsets[8][4] = {{0, 0, 0, 0}, {0, 1, 0, 1}, {0, 0, 0, 0}, {0, 0, 1, 1},
                                         {0, 1, 2, 3}, {0, 1, 0, 1}, {0, 0, 0, 0}, {0, 0, 1, 1}};
    const uint8 *offsets = kOffsets[ch[0] & 7];
    const int step = ch[0] & 8 ? 0 : ch[0] & 0x10 ? -1 : 1;
    uint32 bank = (uint32)ch[4] << 16, count = (uint32)(ch[5] | ch[6] << 8);
    uint16 at = (uint16)(ch[2] | ch[3] << 8);
    count = count ? count : 0x10000;
    g_stats.dma_bytes += count;
    g_rt_cpu.clocks -= (int32)(count * DMA_BYTE_CLOCKS);
    uint32 i = 0, run;
    while (i < count) {
        const uint8 *page = g_rt_cpu.read[(bank | at) >> RT_PAGE_BITS];
        uint32 here = step > 0 ? RT_PAGE_SIZE - (at & RT_PAGE_MASK) : 1;
        here = here < count - i ? here : count - i;
        if (page && step > 0 && ch[1] == 0x18 && (ch[0] & 7) == 1 && g_vmain == 0x80 && !(i & 1) && here >= 2) {
            /* Whole words to video memory, one after another: nearly everything there is. */
            here &= ~1u;
            const uint8 *from = page + (at & RT_PAGE_MASK);
            uint32 changed = 0;
            for (uint32 w = 0; w < here; w += 2) {
                uint16 *word = &g_the_ppu.vram[g_vram_address++ & 0x7FFF];
                uint16 value = (uint16)(from[w] | from[w + 1] << 8);
                changed |= (uint32)(*word ^ value);
                *word = value;
            }
            g_vram_changed |= changed != 0;
        } else if (page && step > 0 && ch[1] == 0x80 && g_wram_port + here <= RT_RAM_SIZE) {
            memmove(g_ram + g_wram_port, page + (at & RT_PAGE_MASK), here);
            g_wram_port = (g_wram_port + here) & (RT_RAM_SIZE - 1);
        } else if (page && step > 0 && ((ch[0] & 7) == 0 || (ch[0] & 7) == 2) && (ch[1] == 0x22 || ch[1] == 0x04) &&
                   (run = ch[1] == 0x22 ? DmaPalette(page + (at & RT_PAGE_MASK), here)
                                        : DmaSprites(page + (at & RT_PAGE_MASK), here)) != 0) {
            here = run;
        } else {
            here = 1;
            uint8 value = page ? page[at & RT_PAGE_MASK] : 0;
            BusBWrite((uint8)(ch[1] + offsets[i & 3]), value);
        }
        at = (uint16)(at + here * (uint32)step);
        i += here;
    }
    ch[2] = (uint8)at;
    ch[3] = (uint8)(at >> 8);
    ch[5] = ch[6] = 0;
}

/* ---- registers ------------------------------------------------------------------ */

static uint16 g_pad;
static uint8 g_multiply_a;
static uint16 g_dividend, g_quotient, g_product;
static uint8 g_hdma_warned;

uint8 RtIoRead(uint32 address) {
    uint32 reg = address & 0xFFFF;
    g_stats.io++;
    if (address & 0x400000)
        return 0;
    switch (reg) {
    case 0x2140: case 0x2141: case 0x2142: case 0x2143:
        return ApuRead(reg & 3);
    case 0x4210: {
        uint8 value = (uint8)(g_nmi_flag ? 0xC2 : 0x42);
        g_nmi_flag = false;
        return value;
    }
    case 0x4211: {
        LatchIrq(Now());
        uint8 value = g_irq ? 0x80 : 0;
        g_irq = false;
        return value;
    }
    case 0x4212: {
        /* Blanking. The pads are always read already, which the game would only wait for. */
        int32 h = Now() % LINE_CLOCKS;
        return (uint8)((LineNow() >= VBLANK_LINE ? 0x80 : 0) | (h >= HBLANK_START || h < 4 ? 0x40 : 0));
    }
    case 0x4214: return (uint8)g_quotient;
    case 0x4215: return (uint8)(g_quotient >> 8);
    case 0x4216: return (uint8)g_product;
    case 0x4217: return (uint8)(g_product >> 8);
    case 0x4218: return (uint8)g_pad;
    case 0x4219: return (uint8)(g_pad >> 8);
    default:
        if (reg >= 0x4300 && reg < 0x4380)
            return g_dma[reg >> 4 & 7][reg & 15];
        return 0;
    }
}

void RtIoWrite(uint32 address, uint8 value) {
    uint32 reg = address & 0xFFFF;
    g_stats.io++;
    if (address & 0x400000)
        return;
    if ((reg & 0xFF00) == 0x2100) {
        BusBWrite((uint8)reg, value);
        return;
    }
    if (reg >= 0x4300 && reg < 0x4380) {
        g_dma[reg >> 4 & 7][reg & 15] = value;
        return;
    }
    switch (reg) {
    case 0x4200:
        LatchIrq(Now());
        g_nmitimen = value;
        if (!(value & 0x30))
            g_irq = false;
        Retime();
        break;
    case 0x4202: g_multiply_a = value; break;
    case 0x4203: g_product = (uint16)(g_multiply_a * value); break;
    case 0x4204: g_dividend = (uint16)((g_dividend & 0xFF00) | value); break;
    case 0x4205: g_dividend = (uint16)((g_dividend & 0x00FF) | value << 8); break;
    case 0x4206:
        g_quotient = value ? (uint16)(g_dividend / value) : 0xFFFF;
        g_product = value ? (uint16)(g_dividend % value) : g_dividend;
        break;
    case 0x4207: case 0x4208: case 0x4209: case 0x420A: {
        LatchIrq(Now());
        uint16 *time = reg < 0x4209 ? &g_htime : &g_vtime;
        *time = reg & 1 ? (uint16)((*time & 0x100) | value) : (uint16)((*time & 0xFF) | (value & 1) << 8);
        Retime();
        break;
    }
    case 0x420B:
        for (int i = 0; i < 8; i++) {
            if (value >> i & 1)
                RunDma(g_dma[i]);
        }
        break;
    case 0x420C:
        if (value && !g_hdma_warned) {
            g_hdma_warned = 1;
            fprintf(stderr, "[rt] HDMA asked for (%02X): not done yet\n", value);
        }
        break;
    default:
        break;
    }
}

/* ---- the routines src/ replaces --------------------------------------------------- */

typedef RecompReturn TrapFunction(CpuState *cpu);
TrapFunction HleBsxChannelLookup, HleBsxClockPoll, HleBsxSceneTick, HleBsxSramChecksum, HleBsxEpisodeExit,
    HleSoundPlayMusic, HleSoundPlayEffect, HleTextDrawGlyph, HleTextDrawPending, HleTextOpcode, HleMouseX,
    HleMouseY;

/* As in recomp/<part>/bankc0.cfg: the same in all three parts. */
static const struct {
    uint16 address;
    TrapFunction *function;
} kTraps[] = {
    {0xEE80, HleBsxChannelLookup}, {0xEEBF, HleBsxClockPoll},   {0xD32A, HleBsxSceneTick},
    {0xF25A, HleBsxSramChecksum},  {0xF4A4, HleBsxEpisodeExit}, {0xCAEE, HleSoundPlayMusic},
    {0xCAFC, HleSoundPlayEffect},  {0xF7B1, HleTextDrawGlyph},  {0xF65B, HleTextDrawPending},
    {0xFC7F, HleTextOpcode},       {0xD279, HleMouseX},         {0xD289, HleMouseY},
};
enum { TRAP_COUNT = sizeof(kTraps) / sizeof(kTraps[0]), TRAP_WAIT = 0xFE, WDM = 0x42 };

/* $C0:C76A waits for the frame counter: REP #$20 / CMP $40F6 / BNE +3 / BRL out / BRL back. The
 * jump back becomes the trap, and the time until the next interrupt passes at once. */
enum { WAIT_LOOP = 0xC776, WAIT_BACK = 0xC780 };
static const uint8 kWaitBack[3] = {0x82, 0xF3, 0xFF};

void RtTrap(uint8 number) {
    RtCpu *c = &g_rt_cpu;
    if (number == TRAP_WAIT) {
        if (c->clocks > 0) {
            g_stats.parked += (uint32)c->clocks;
            c->clocks = 0;
        }
        c->pc = WAIT_LOOP;
        return;
    }
    if (number >= TRAP_COUNT)
        return;
    g_stats.traps++;
    /* Each leaves as the routine's own RTS would: S past the return address. */
    uint16 back = WramRead16(g_ram, (uint32)c->s + 1);
    g_cpu.A = c->a;
    g_cpu.X = c->x;
    g_cpu.Y = c->y;
    g_cpu.S = c->s;
    g_cpu.D = c->d;
    kTraps[number].function(&g_cpu);
    c->a = g_cpu.A;
    c->x = g_cpu.X;
    c->y = g_cpu.Y;
    c->s = g_cpu.S;
    c->pc = (uint16)(back + 1);
}

static void InstallTraps(void) {
    for (int i = 0; i < TRAP_COUNT; i++) {
        uint8 *code = RomPtr(0xC00000u | kTraps[i].address);
        code[0] = WDM;
        code[1] = (uint8)i;
    }
    uint8 *back = RomPtr(0xC00000u | WAIT_BACK);
    if (memcmp(back, kWaitBack, sizeof(kWaitBack)) == 0) {
        back[0] = WDM;
        back[1] = TRAP_WAIT;
    } else {
        fprintf(stderr, "[rt] the frame wait isn't where it should be: it'll be slow\n");
    }
}

/* ---- setting up ------------------------------------------------------------------- */

static void MapMemory(void) {
    RtCpu *c = &g_rt_cpu;
    memset(c->read, 0, sizeof(c->read));
    memset(c->write, 0, sizeof(c->write));
    for (int page = 0; page < RT_PAGES; page++) {
        int bank = page >> 3, slot = page & 7;
        uint8 *rom = g_rom_image + ((uint32)(bank & 0x3F) << 16 & (RT_ROM_SIZE - 1)) + slot * RT_PAGE_SIZE;
        uint8 *ram = NULL;
        if (bank == 0x7E || bank == 0x7F) {
            ram = g_ram + (bank & 1) * 0x10000 + slot * RT_PAGE_SIZE;
        } else if (!(bank & 0x40)) {
            if (slot == 0)
                ram = g_ram;
            else if (slot == 3)
                ram = g_sram + (bank & 3) * RT_PAGE_SIZE;
            else if (slot < 4)
                continue;  /* registers */
        }
        c->read[page] = ram ? ram : rom;
        c->write[page] = ram;
    }
}

static void Reset(void) {
    memset(g_ram, 0, sizeof(g_ram));
    memset(&g_the_ppu, 0, sizeof(g_the_ppu));
    g_vram_changed = g_cgram_changed = true;
    g_picture_changes = RT_VRAM_CHANGED | RT_PALETTE_CHANGED;
    g_band_count = 0;
    g_open_row = 0;
    memset(g_dma, 0, sizeof(g_dma));
    memset(g_apu_port, 0, sizeof(g_apu_port));
    g_apu = APU_READY;
    g_apu_next = 0;
    g_second_bank = false;
    g_nmitimen = 0;
    g_htime = g_vtime = 0x1FF;
    g_irq = g_nmi_flag = false;
    g_over = 0;
    g_vram_address = g_cgram_index = g_oam_index = 0;
    g_vmain = 0;
    g_wram_port = 0;
    MapMemory();
    RtCpu *c = &g_rt_cpu;
    c->a = c->x = c->y = c->d = 0;
    c->s = 0x1FF;
    c->db = c->pb = 0;
    c->p = RT_P_M | RT_P_X | RT_P_I;
    c->emulation = true;
    c->pc = WramRead16(c->read[VECTOR_RESET >> RT_PAGE_BITS], VECTOR_RESET & RT_PAGE_MASK);
}

void RtSetDataDir(const char *dir) { snprintf(g_data_dir, sizeof(g_data_dir), "%s", dir); }

bool snesrecomp_exe_dir_path(const char *leaf, char *path, size_t size) {
    return snprintf(path, size, "%s/%s", g_data_dir, leaf) < (int)size;
}

static const char *const kPartKeys[PART_COUNT] = {"zen", "chu", "kou"};

bool RtLoadPart(const char *part, const char *language, const char **error) {
    static char why[320];
    int number = 0;
    while (number < PART_COUNT && strcmp(part, kPartKeys[number]) != 0)
        number++;
    if (number == PART_COUNT) {
        *error = "no such part";
        return false;
    }
    char path[300];
    snprintf(path, sizeof(path), "%s/images/%s.sfc", g_data_dir, part);
    if (!g_rom_image)
        g_rom_image = (uint8 *)malloc(RT_ROM_SIZE);
    FILE *f = g_rom_image ? fopen(path, "rb") : NULL;
    size_t got = f ? fread(g_rom_image, 1, RT_ROM_SIZE, f) : 0;
    if (f)
        fclose(f);
    if (got != RT_ROM_SIZE) {
        snprintf(why, sizeof(why), !g_rom_image ? "not enough memory" : f ? "%s is too short" : "can't open %s", path);
        *error = why;
        return false;
    }
    g_part = number;
    GameSoundsLoad(part);
    AudioPackLoad(number);
    RtGameSetLanguage(language);
    TextSetLanguage(language);
    TextOnImageLoaded(number);
    ArtLoad(language, number);
    EndingsOnImageLoaded(number);
    TitleOnImageLoaded(number, false);
    InstallTraps();
    Reset();
    return true;
}

/* ---- running ---------------------------------------------------------------------- */

/* Whether the registers the art rules read by are as they were last frame. The game changes some
 * of them part way down the screen and back again. */
static bool LayersHeld(void) {
    static struct {
        uint16 scroll[8], tiles;
        uint8 maps[4], mode;
    } last, now;
    memcpy(now.scroll, g_the_ppu.hScroll, sizeof(g_the_ppu.hScroll));
    memcpy(now.scroll + 4, g_the_ppu.vScroll, sizeof(g_the_ppu.vScroll));
    now.tiles = g_the_ppu.bgTileAdr;
    memcpy(now.maps, g_the_ppu.bgXsc, sizeof(now.maps));
    now.mode = g_the_ppu.bgmode;
    bool held = memcmp(&last, &now, sizeof(now)) == 0;
    last = now;
    return held;
}

static void ArtBeforeFrame(void) {
    static int settled;
    bool held = LayersHeld() && !g_vram_changed;
    if (!held || g_cgram_changed)
        settled = 0;
    if (settled < ART_SETTLE_FRAMES)
        g_picture_changes |= RT_VRAM_CHANGED;  /* the art rules write to it themselves */
    g_vram_changed = g_cgram_changed = false;
    if (settled < ART_SETTLE_FRAMES) {
        settled++;
        if (held)
            ArtPictureHeld();
        ArtOnFrame();
    }
}

static uint32 Crc32(uint32 crc, const void *data, size_t size) {
    static uint32 table[256];
    if (!table[1]) {
        for (uint32 i = 0; i < 256; i++) {
            uint32 r = i;
            for (int bit = 0; bit < 8; bit++)
                r = r >> 1 ^ (r & 1 ? 0xEDB88320u : 0);
            table[i] = r;
        }
    }
    const uint8 *p = (const uint8 *)data;
    while (size--)
        crc = crc >> 8 ^ table[(crc ^ *p++) & 0xFF];
    return crc;
}

/* ---- states --------------------------------------------------------------------------- */

enum { STATE_FORMAT = 1 };

typedef struct StateHeader {
    char magic[4];  /* "PVSQ" */
    uint32 format, size, part;
} StateHeader;

/* Goes through everything that makes up the machine, and copies it one way or the other. What's
 * worked out from the rest isn't in it: the memory map, the bands, what the art rules remember. */
static size_t WalkState(uint8 *state, bool load) {
    RtCpu *c = &g_rt_cpu;
    size_t at = sizeof(StateHeader);
#define KEEP(thing)                                         \
    do {                                                    \
        if (state && load)                                  \
            memcpy(&(thing), state + at, sizeof(thing));    \
        else if (state)                                     \
            memcpy(state + at, &(thing), sizeof(thing));    \
        at += sizeof(thing);                                \
    } while (0)
    KEEP(g_ram);
    KEEP(g_sram);
    KEEP(g_the_ppu.vram);
    KEEP(g_the_ppu.cgram);
    KEEP(g_the_ppu.oam);
    KEEP(g_the_ppu.regs);
    KEEP(g_vram_address);
    KEEP(g_vmain);
    KEEP(g_scroll_latch);
    KEEP(g_cgram_latch);
    KEEP(g_oam_latch);
    KEEP(g_cgram_index);
    KEEP(g_oam_index);
    KEEP(c->a);
    KEEP(c->x);
    KEEP(c->y);
    KEEP(c->s);
    KEEP(c->d);
    KEEP(c->pc);
    KEEP(c->db);
    KEEP(c->pb);
    KEEP(c->p);
    KEEP(c->emulation);
    KEEP(g_over);
    KEEP(g_nmitimen);
    KEEP(g_htime);
    KEEP(g_vtime);
    KEEP(g_irq);
    KEEP(g_nmi_flag);
    KEEP(g_apu);
    KEEP(g_apu_port);
    KEEP(g_apu_next);
    KEEP(g_second_bank);
    KEEP(g_dma);
    KEEP(g_wram_port);
    KEEP(g_multiply_a);
    KEEP(g_dividend);
    KEEP(g_quotient);
    KEEP(g_product);
#undef KEEP
    return at;
}

size_t RtStateSize(void) { return WalkState(NULL, false); }

void RtSaveState(void *state) {
    StateHeader header = {{'P', 'V', 'S', 'Q'}, STATE_FORMAT, (uint32)RtStateSize(), (uint32)g_part};
    memcpy(state, &header, sizeof(header));
    WalkState((uint8 *)state, false);
}

int RtStatePart(const void *state, size_t size) {
    StateHeader header;
    if (size < sizeof(header))
        return -1;
    memcpy(&header, state, sizeof(header));
    if (memcmp(header.magic, "PVSQ", 4) != 0 || header.format != STATE_FORMAT || header.size != size ||
        size != RtStateSize() || header.part >= PART_COUNT)
        return -1;
    return (int)header.part;
}

bool RtLoadState(const void *state, size_t size) {
    if (g_part < 0 || RtStatePart(state, size) != g_part)
        return false;
    WalkState((uint8 *)(uintptr_t)state, true);
    g_vram_changed = g_cgram_changed = true;
    g_picture_changes = RT_VRAM_CHANGED | RT_PALETTE_CHANGED;
    TitleCancel();
    GameSoundsBank(g_second_bank);
    return true;
}

int RtPart(void) { return g_part; }
uint8 *RtSaveMemory(void) { return g_sram; }

/* ---- a frame ---------------------------------------------------------------------------- */

void RtRunFrame(uint16 pad) {
    RtCpu *c = &g_rt_cpu;
    memset(&g_stats, 0, sizeof(g_stats));
    c->instructions = 0;
    ArtBeforeFrame();
    g_ram[WRAM_PVS_PART] = (uint8)g_part;
    AudioOnFrame(g_ram, g_part, PacingIsHolding(), false);
    g_band_count = 0;
    g_open_row = 0;

    int32 now = g_over;
    g_latched = now;
    g_pad = pad;
    /* Sprite memory's address goes back to where the game set it as blanking starts; the game
     * always sets it again, so that isn't done. */
    if (g_nmitimen & 0x80) {
        g_nmi_flag = true;
        c->clocks = 0;
        RtCpuInterrupt(VECTOR_NMI);
        now -= c->clocks;
    }
    while (now < FIELD_CLOCKS) {
        if (g_irq && !(c->p & RT_P_I)) {
            c->clocks = 0;
            RtCpuInterrupt(VECTOR_IRQ);
            now -= c->clocks;
            g_irq = false;  /* taken; the handler changes the time, which would clear it */
        }
        g_target = NextStop(now);
        c->clocks = g_target - now;
        RtCpuRun();
        now = Now();
        LatchIrq(now);
    }
    g_over = now - FIELD_CLOCKS;
    CloseBand(ROWS);
    if (TitleIsCovering()) {
        /* The game is checking the time, with the satellite's mascots: the screen stays dark. */
        enum { FORCED_BLANK = 0x80 };  /* and no brightness */
        for (int i = 0; i < g_band_count; i++)
            g_bands[i].regs.inidisp = FORCED_BLANK;
    }
    g_picture_changes |= (g_vram_changed ? RT_VRAM_CHANGED : 0u) | (g_cgram_changed ? RT_PALETTE_CHANGED : 0u);
    g_stats.instructions = c->instructions;
}

const RtStats *RtFrameStats(void) { return &g_stats; }

int RtClockFrames(void) {
    return (g_ram[WRAM_MINUTE] * 60 + g_ram[WRAM_SECOND]) * 60 + g_ram[WRAM_FRAME];
}

/* ---- checking ---------------------------------------------------------------------- */

uint32 RtStateHash(void) {
    uint32 crc = ~0u;
    crc = Crc32(crc, g_ram, sizeof(g_ram));
    crc = Crc32(crc, g_the_ppu.vram, sizeof(g_the_ppu.vram));
    crc = Crc32(crc, g_the_ppu.cgram, sizeof(g_the_ppu.cgram));
    crc = Crc32(crc, g_the_ppu.oam, sizeof(g_the_ppu.oam));
    return ~crc;
}

bool RtDumpState(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f)
        return false;
    fwrite(g_ram, 1, sizeof(g_ram), f);
    fwrite(g_the_ppu.vram, 1, sizeof(g_the_ppu.vram), f);
    fwrite(g_the_ppu.cgram, 1, sizeof(g_the_ppu.cgram), f);
    fwrite(g_the_ppu.oam, 1, sizeof(g_the_ppu.oam), f);
    return fclose(f) == 0;
}
