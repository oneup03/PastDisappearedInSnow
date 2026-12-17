#pragma once
#include "types.h"

/* The registers that shape the picture, under the framework's names for those src/ uses.
 * Scrolls are as written, ten bits or more. */
#define PPU_REGISTERS                                                                   \
    uint8 inidisp, obsel, bgmode, mosaic, setini, cgwsel, cgadsub;                      \
    uint8 bgXsc[4];                                                                     \
    uint8 window1left, window1right, window2left, window2right;                         \
    uint8 screenEnabled[2], screenWindowed[2];                                          \
    uint16 bgTileAdr, wbgobjlog;                                                        \
    uint16 fixedColor; /* as a palette entry: 5 bits each, red lowest */                \
    uint16 hScroll[4], vScroll[4];                                                      \
    uint32 windowsel;

typedef struct PpuRegs {
    PPU_REGISTERS
} PpuRegs;

typedef struct Ppu {
    uint16 vram[0x8000];
    uint16 cgram[0x100];
    uint8 oam[0x220];
    union {
        struct {
            PPU_REGISTERS
        };
        PpuRegs regs;
    };
    /* Only so that the PC's frame dumps in src/bsx_hle.c compile. */
    const uint8 *renderBuffer;
    int renderPitch;
} Ppu;

extern Ppu *g_ppu;

#define PPU_objTileAdr1(ppu) (((ppu)->obsel & 7) << 13)
#define PPU_objTileAdr2(ppu) (PPU_objTileAdr1(ppu) + ((((ppu)->obsel & 0x18) + 8) << 9))
