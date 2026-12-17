#pragma once
#include <stdint.h>

enum { PIC_REFERENCE_PITCH = 256 };

void ReferenceMemory(const uint16_t *vram, const uint16_t *cgram, const uint8_t *oam);
void ReferenceWrite(uint8_t reg, uint8_t value);
/* Rows from-to (from 0), as 0xRRGGBBAA, with the registers as last written. */
void ReferenceRows(int from, int to, uint32_t *pixels);
