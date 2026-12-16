#pragma once
#include "types.h"

/* The picture chip's memory and registers, under the framework's names for those src/ uses.
 * Scrolls are as written, ten bits or more. */
typedef struct Ppu {
    uint16 vram[0x8000];
    uint16 cgram[0x100];
    uint8 oam[0x220];
    uint8 inidisp, obsel, bgmode, mosaic, setini, cgwsel, cgadsub;
    uint8 bgXsc[4];
    uint16 bgTileAdr;
    uint16 hScroll[4], vScroll[4];
    uint32 windowsel;
    uint8 window1left, window1right, window2left, window2right;
    uint16 wbgobjlog;
    uint8 screenEnabled[2], screenWindowed[2];
    uint16 fixedColor;  /* as a palette entry: 5 bits each, red lowest */
    /* Only so that the PC's frame dumps in src/bsx_hle.c compile. */
    const uint8 *renderBuffer;
    int renderPitch;
} Ppu;

extern Ppu *g_ppu;

#define PPU_objTileAdr1(ppu) (((ppu)->obsel & 7) << 13)
#define PPU_objTileAdr2(ppu) (PPU_objTileAdr1(ppu) + ((((ppu)->obsel & 0x18) + 8) << 9))
