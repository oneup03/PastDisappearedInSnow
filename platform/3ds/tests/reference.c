/* The same picture from snesrecomp's renderer, which the PC version uses. Built with its headers,
 * not ours, as both have a Ppu: the registers come as writes. */
#include "reference.h"

#include <string.h>

#include "snes/ppu.h"
#include "snes/ppu_legacy.h"
#include "snes/snes.h"

static Snes g_the_snes;
Snes *g_snes = &g_the_snes;
unsigned char g_snesrecomp_last_hdmaen;
int snes_frame_counter;
static Ppu *g_reference;

void ReferenceMemory(const uint16_t *vram, const uint16_t *cgram, const uint8_t *oam) {
    if (!g_reference) {
        g_reference = ppu_init();
        ppu_reset(g_reference);
    }
    memcpy(g_reference->vram, vram, 0x10000);
    memcpy(g_reference->cgram, cgram, 0x200);
    memcpy(g_reference->oam, oam, 0x200);
    memcpy(g_reference->highOam, oam + 0x200, 0x20);
}

void ReferenceWrite(uint8_t reg, uint8_t value) { ppu_write(g_reference, reg, value); }

void ReferenceRows(int from, int to, uint32_t *pixels) {
    static uint32_t line[PIC_REFERENCE_PITCH * 240];
    PpuBeginDrawing(g_reference, (uint8_t *)line, PIC_REFERENCE_PITCH * 4, kPpuRenderFlags_NewRenderer);
    for (int y = from; y < to; y++) {
        PpuDrawDetachedLine(g_reference, y + 1);
        for (int x = 0; x < 256; x++)
            pixels[y * 256 + x] = line[y * PIC_REFERENCE_PITCH + x] << 8 | 0xFF;
    }
}
