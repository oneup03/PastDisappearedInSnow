/* PictureDraw: the picture on the CPU, the plain way. See picture.h. */
#include <string.h>

#include "picture.h"
#include "picture_regs.h"

bool WindowCovers(const PpuRegs *r, int layer, int x) {
    unsigned select = r->windowsel >> layer * 4 & 15;
    bool in1 = (x >= r->window1left && x <= r->window1right) != (bool)(select & 1);
    bool in2 = (x >= r->window2left && x <= r->window2right) != (bool)(select & 4);
    if (!(select & 8))
        return (select & 2) && in1;
    if (!(select & 2))
        return in2;
    switch (r->wbgobjlog >> layer * 2 & 3) {
    case 0: return in1 || in2;
    case 1: return in1 && in2;
    case 2: return in1 != in2;
    default: return in1 == in2;
    }
}

void LayerSpans(const PpuRegs *r, int layer, int screen, Spans *out) {
    out->count = 0;
    if (!(r->screenEnabled[screen] >> layer & 1))
        return;
    if (!(r->screenWindowed[screen] >> layer & 1) || !(r->windowsel >> layer * 4 & 10)) {
        out->count = 1;
        out->at[0].from = 0;
        out->at[0].to = PIC_WIDTH;
        return;
    }
    /* It can only change where a window starts or ends. */
    const int edges[4] = {r->window1left, r->window1right + 1, r->window2left, r->window2right + 1};
    for (int x = 0; x < PIC_WIDTH;) {
        int next = PIC_WIDTH;
        for (int i = 0; i < 4; i++) {
            if (edges[i] > x && edges[i] < next)
                next = edges[i];
        }
        if (!WindowCovers(r, layer, x)) {
            if (out->count && out->at[out->count - 1].to == x) {
                out->at[out->count - 1].to = (int16)next;
            } else {
                out->at[out->count].from = (int16)x;
                out->at[out->count++].to = (int16)next;
            }
        }
        x = next;
    }
}

/* One row of one screen: the front pixel's depth, colour and layer. */
typedef struct Row {
    uint8 depth[PIC_WIDTH], layer[PIC_WIDTH];
    uint16 colour[PIC_WIDTH];
} Row;

static void Put(Row *row, const Spans *spans, const uint8 *depth, const uint8 *layer, const uint16 *colour) {
    for (int s = 0; s < spans->count; s++) {
        for (int x = spans->at[s].from; x < spans->at[s].to; x++) {
            if (depth[x] > row->depth[x]) {
                row->depth[x] = depth[x];
                row->layer[x] = layer[x];
                row->colour[x] = colour[x];
            }
        }
    }
}

static int Pixel(const uint16 *vram, uint32 tile_at, int planes, int x, int y) {
    int value = 0;
    for (int plane = 0; plane < planes; plane += 2) {
        uint16 word = vram[(tile_at + (uint32)(y + plane * 4)) & 0x7FFF];
        value |= (word >> (7 - x) & 1) << plane | (word >> (15 - x) & 1) << (plane + 1);
    }
    return value;
}

static void BackgroundRow(const PpuRegs *r, int layer, int y, uint8 *depth, uint8 *layers, uint16 *colour) {
    const uint16 *vram = g_ppu->vram;
    const int mode = r->bgmode & 7, planes = mode == 1 && layer < 2 ? 4 : 2;
    const bool big = r->bgmode >> (4 + layer) & 1, wide = r->bgXsc[layer] & 1, tall = r->bgXsc[layer] & 2;
    const int mosaic = MosaicOn(r, layer) ? (r->mosaic >> 4) + 1 : 1;
    const int tile_shift = big ? 4 : 3;
    const uint32 map = MapAddress(r, layer), tiles = TilesAddress(r, layer);
    /* (the chip's first row is line 1) */
    int line = y + 1;
    int sy = line - (mosaic > 1 ? line % mosaic : 0) + r->vScroll[layer];
    for (int x = 0; x < PIC_WIDTH; x++) {
        int sx = x - x % mosaic + r->hScroll[layer];
        int column = sx >> tile_shift, row = sy >> tile_shift;
        uint32 at = map + (uint32)((row & 31) << 5 | (column & 31));
        if (wide && (column & 32))
            at += 0x400;
        if (tall && (row & 32))
            at += wide ? 0x800 : 0x400;
        uint16 entry = vram[at & 0x7FFF];
        int px = sx & ((1 << tile_shift) - 1), py = sy & ((1 << tile_shift) - 1);
        if (entry & 0x4000)
            px = (1 << tile_shift) - 1 - px;
        if (entry & 0x8000)
            py = (1 << tile_shift) - 1 - py;
        uint32 tile = (entry & 0x3FF) + (uint32)(px >> 3) + (uint32)(py >> 3) * 16;
        int value = Pixel(vram, tiles + (tile & 0x3FF) * (uint32)(planes * 4), planes, px & 7, py & 7);
        depth[x] = value ? (uint8)LayerDepth(r, layer, entry >> 13 & 1) : 0;
        layers[x] = (uint8)layer;
        colour[x] = g_ppu->cgram[(((entry >> 10 & 7) << planes) + value + (mode == 0 ? layer * 32 : 0)) & 0xFF];
    }
}

/* The chip takes the first 32 sprites on a row and 34 of their 8-pixel pieces, the last first. */
static void SpriteRow(const PpuRegs *r, int y, uint8 *depth, uint8 *layers, uint16 *colour) {
    enum { MAX_SPRITES = 32, MAX_PIECES = 34 };
    Sprite found[MAX_SPRITES];
    int count = 0, pieces = 0;
    memset(depth, 0, PIC_WIDTH);
    for (int i = 0; i < 128 && count < MAX_SPRITES; i++) {
        Sprite s = SpriteAt(r, g_ppu->oam, i);
        if (((y - s.y) & 0xFF) < s.size && s.x + s.size > 0)
            found[count++] = s;
    }
    while (count--) {
        const Sprite *s = &found[count];
        int py = (y - s->y) & 0xFF;
        if (s->flip_y)
            py = s->size - 1 - py;
        for (int piece = 0; piece < s->size; piece += 8) {
            int left = s->x + piece;
            if (left <= -8 || left >= PIC_WIDTH)
                continue;
            if (++pieces > MAX_PIECES)
                return;
            for (int x = left < 0 ? 0 : left; x < left + 8 && x < PIC_WIDTH; x++) {
                int px = s->flip_x ? s->size - 1 - (x - s->x) : x - s->x;
                int tile = ((s->tile + (py >> 3) * 16) & 0xF0) | ((s->tile + (px >> 3)) & 15);
                int value = Pixel(g_ppu->vram, SpriteTilesAddress(r, s->second) + (uint32)tile * 16, 4, px & 7, py & 7);
                if (!value)
                    continue;
                depth[x] = (uint8)LayerDepth(r, LAYER_SPRITES, s->priority);
                /* Only the upper four palettes take part in colour maths. */
                layers[x] = s->palette < 4 ? LAYER_COUNT : LAYER_SPRITES;
                colour[x] = g_ppu->cgram[128 + s->palette * 16 + value];
            }
        }
    }
}

static bool ColourRegion(const PpuRegs *r, unsigned when, int x) {
    return when == 0 ? false : when == 3 ? true : WindowCovers(r, LAYER_BACKDROP, x) == (when == 2);
}

void PictureDraw(uint32 *pixels) {
    int band_count;
    const RtBand *bands = RtBands(&band_count);
    for (int b = 0, y = 0; b < band_count; b++) {
        const PpuRegs *r = &bands[b].regs;
        int end = b + 1 < band_count ? bands[b + 1].row : PIC_HEIGHT;
        Spans spans[2][5];
        for (int screen = 0; screen < 2; screen++) {
            for (int layer = 0; layer < 5; layer++)
                LayerSpans(r, layer, screen, &spans[screen][layer]);
        }
        for (; y < end; y++) {
            uint32 *out = pixels + y * PIC_WIDTH;
            if (Blank(r)) {
                for (int x = 0; x < PIC_WIDTH; x++)
                    out[x] = 0xFF;
                continue;
            }
            Row rows[2];
            for (int screen = 0; screen < 2; screen++) {
                memset(rows[screen].depth, 0, sizeof(rows[screen].depth));
                memset(rows[screen].layer, LAYER_BACKDROP, sizeof(rows[screen].layer));
                for (int x = 0; x < PIC_WIDTH; x++)
                    rows[screen].colour[x] = screen ? r->fixedColor : g_ppu->cgram[0];
            }
            for (int layer = 0; layer < 5; layer++) {
                uint8 depth[PIC_WIDTH], layers[PIC_WIDTH];
                uint16 colour[PIC_WIDTH];
                if (!spans[0][layer].count && !spans[1][layer].count)
                    continue;
                if ((r->bgmode & 7) == 1 && layer == 3)
                    continue;
                if (layer == LAYER_SPRITES)
                    SpriteRow(r, y, depth, layers, colour);
                else
                    BackgroundRow(r, layer, y, depth, layers, colour);
                for (int screen = 0; screen < 2; screen++)
                    Put(&rows[screen], &spans[screen][layer], depth, layers, colour);
            }
            const int bright = r->inidisp & 15;
            for (int x = 0; x < PIC_WIDTH; x++) {
                int colour = rows[0].colour[x], layer = rows[0].layer[x];
                bool black = ColourRegion(r, r->cgwsel >> 6, x);
                if (black)
                    colour = 0;
                bool maths = (r->cgadsub >> layer & 1) && layer < LAYER_COUNT && !ColourRegion(r, r->cgwsel >> 4 & 3, x);
                bool use_sub = r->cgwsel & 2;
                int other = use_sub ? rows[1].colour[x] : r->fixedColor;
                /* Halving is off for a black pixel, and where the subscreen has nothing but the
                 * fixed colour. */
                bool half = (r->cgadsub & 0x40) && !black && !(use_sub && rows[1].layer[x] == LAYER_BACKDROP);
                uint32 rgba = 0xFF;
                for (int c = 0; c < 3; c++) {
                    int value = colour >> c * 5 & 31;
                    if (maths) {
                        int with = other >> c * 5 & 31;
                        value = r->cgadsub & 0x80 ? value - with : value + with;
                        value = value < 0 ? 0 : value;
                        value = half ? value >> 1 : value;
                        value = value > 31 ? 31 : value;
                    }
                    rgba |= (uint32)((value << 3 | value >> 2) * bright / 15) << (24 - c * 8);
                }
                out[x] = rgba;
            }
        }
    }
}
