#pragma once
#include "types.h"

extern uint8 g_ram[0x20000];

/* A ROM address in the pack's own banks, $C0-$CF, or its bytes' file offset. */
extern uint8 *g_rom_image;
static inline uint8 *RomPtr(uint32 addr) { return g_rom_image + (addr & 0xFFFFF); }
