#pragma once
#include "rt.h"
#include "types.h"

/* What picture.c and picture_draw.c both read out of the registers. Layers are 0-3 for BG1-4, 4 for
 * the sprites, and 5 for the backdrop and the colour window. */
enum { LAYER_SPRITES = 4, LAYER_BACKDROP = 5, LAYER_COUNT = 6 };

static inline bool Blank(const PpuRegs *r) { return (r->inidisp & 0x80) || !(r->inidisp & 15); }
static inline uint32 MapAddress(const PpuRegs *r, int layer) { return (uint32)(r->bgXsc[layer] >> 2) << 10; }
static inline uint32 TilesAddress(const PpuRegs *r, int layer) {
    return (uint32)(r->bgTileAdr >> layer * 4 & 15) << 12;
}
static inline uint32 SpriteTilesAddress(const PpuRegs *r, bool second) {
    uint32 at = (uint32)(r->obsel & 7) << 13;
    return second ? at + ((uint32)((r->obsel >> 3 & 3) + 1) << 12) : at;
}
static inline bool MosaicOn(const PpuRegs *r, int layer) { return (r->mosaic >> 4) && (r->mosaic >> layer & 1); }

/* A layer's depth, from 1 at the back: mode 1's, or mode 0's without BG3 brought forward. */
static inline int LayerDepth(const PpuRegs *r, int layer, int priority) {
    static const uint8 kMode0[4][2] = {{8, 11}, {7, 10}, {2, 5}, {1, 4}}, kSprites[4] = {3, 6, 9, 12};
    if (layer == LAYER_SPRITES)
        return kSprites[priority];
    if (layer == 2 && priority && (r->bgmode & 0xF) == 9)
        return 13;
    return kMode0[layer][priority];
}

/* A sprite, unpacked. */
typedef struct Sprite {
    int x, y, size;
    int tile, palette, priority;
    bool second, flip_x, flip_y;
} Sprite;

static inline Sprite SpriteAt(const PpuRegs *r, const uint8 *oam, int index) {
    static const uint8 kSizes[8][2] = {{8, 16}, {8, 32}, {8, 64}, {16, 32}, {16, 64}, {32, 64}, {16, 32}, {16, 32}};
    const uint8 *s = oam + index * 4;
    int high = oam[0x200 + (index >> 2)] >> (index & 3) * 2;
    return (Sprite){
        .x = high & 1 ? s[0] - 256 : s[0],
        .y = s[1],
        .size = kSizes[r->obsel >> 5][high >> 1 & 1],
        .tile = s[2],
        .palette = s[3] >> 1 & 7,
        .priority = s[3] >> 4 & 3,
        .second = s[3] & 1,
        .flip_x = s[3] & 0x40,
        .flip_y = s[3] & 0x80,
    };
}

/* Where a layer is hidden by the windows: up to 5 spans of a row, all the same down a band. */
typedef struct Spans {
    int count;
    struct {
        int16 from, to;
    } at[5];
} Spans;

bool WindowCovers(const PpuRegs *r, int layer, int x);
/* Where the layer shows on the main screen (0) or the subscreen (1). */
void LayerSpans(const PpuRegs *r, int layer, int screen, Spans *out);
