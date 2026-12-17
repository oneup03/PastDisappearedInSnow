/* PictureBuild: the picture as textures and rectangles for a GPU. See picture.h.
 *
 * A background's whole map is one texture, so a layer is a rectangle or two however it scrolls.
 * The game changes few tiles: nearly every frame none, and text a handful. So each texture is kept,
 * and only tiles whose map entry, pixels or palette changed are drawn into it again. Sprites' tiles
 * go to slots in a texture of their own as they're first seen. */
#include "picture.h"

#include <string.h>

#include "picture_regs.h"

enum {
    MAP_TILES = 1024,
    TILE_PIXELS = 64,
    UNITS = 4096,   /* video memory in 8-word pieces: half a 4-plane tile, or a 2-plane one */
    GROUPS = 64,    /* the palette in 4-colour pieces */
    SPRITE_KEYS = 512 * 8,
    SPRITE_SLOTS = 1024,
    NO_SLOT = 0xFFFF,
    BACKGROUNDS = 3,
};

/* ---- what has changed --------------------------------------------------------- */

static uint16 g_vram[0x8000], g_palette[256];  /* as of the last frame */
static uint16 g_colours[256];                  /* the palette as texels */
static bool g_started, g_any_unit, g_any_group;
static uint8 g_unit[UNITS], g_group[GROUPS];

static void FindChanges(void) {
    unsigned changes = RtPictureChanges();
    if (!g_started)
        changes = RT_VRAM_CHANGED | RT_PALETTE_CHANGED;
    if (g_any_unit)
        memset(g_unit, 0, sizeof(g_unit));
    if (g_any_group)
        memset(g_group, 0, sizeof(g_group));
    g_any_unit = g_any_group = false;
    if (changes & RT_VRAM_CHANGED) {
        for (int i = 0; i < UNITS; i++) {
            uint16 *was = g_vram + i * 8;
            const uint16 *now = g_ppu->vram + i * 8;
            if (memcmp(was, now, 16) != 0) {
                memcpy(was, now, 16);
                g_unit[i] = 1;
                g_any_unit = true;
            }
        }
    }
    if (changes & RT_PALETTE_CHANGED) {
        for (int i = 0; i < 256; i++) {
            uint16 c = g_ppu->cgram[i];
            if (c != g_palette[i] || !g_started) {
                g_palette[i] = c;
                g_colours[i] = (uint16)((c & 31) << 11 | (c >> 5 & 31) << 6 | (c >> 10 & 31) << 1 | 1);
                g_group[i >> 2] = 1;
                g_any_group = true;
            }
        }
    }
    g_started = true;
}

static bool TileChanged(uint32 at, int planes) {
    uint32 unit = at >> 3 & (UNITS - 1);
    return g_unit[unit] || (planes == 4 && g_unit[(unit + 1) & (UNITS - 1)]);
}

static bool PaletteChanged(int first, int planes) {
    const uint8 *group = g_group + (first >> 2);
    return planes == 2 ? group[0] : group[0] | group[1] | group[2] | group[3];
}

/* ---- tiles -------------------------------------------------------------------- */

/* A texel's place in its tile: x's bits and y's bits taken in turn. */
static uint8 g_morton[8][8];
static uint32 g_spread[256];  /* a byte's bits, highest first, one to each four bits from the lowest */

static void MakeTables(void) {
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++) {
            int at = 0;
            for (int bit = 0; bit < 3; bit++)
                at |= (x >> bit & 1) << bit * 2 | (y >> bit & 1) << (bit * 2 + 1);
            g_morton[y][x] = (uint8)at;
        }
    }
    for (int i = 0; i < 256; i++) {
        for (int x = 0; x < 8; x++)
            g_spread[i] |= (uint32)(i >> (7 - x) & 1) << x * 4;
    }
}

/* Cells are 8x8, numbered along the rows from the top left, which is also their order in memory. */
static uint16 *Cell(Picture *pic, int texture, int cell) {
    uint32 at = (uint32)cell * TILE_PIXELS * 2;
    if (at < pic->written[texture].from)
        pic->written[texture].from = at;
    if (at + TILE_PIXELS * 2 > pic->written[texture].to)
        pic->written[texture].to = at + TILE_PIXELS * 2;
    pic->tiles_written++;
    return pic->textures[texture] + cell * TILE_PIXELS;
}

/* False if there's nothing in it. flips: 1 left to right, 2 top to bottom. */
static bool DrawTile(uint16 *to, uint32 at, int planes, const uint16 *colours, int flips) {
    uint32 any = 0;
    for (int y = 0; y < 8; y++) {
        uint32 from = at + (uint32)(flips & 2 ? 7 - y : y);
        uint16 low = g_ppu->vram[from & 0x7FFF];
        uint32 row = g_spread[low & 0xFF] | g_spread[low >> 8] << 1;
        if (planes == 4) {
            uint16 high = g_ppu->vram[(from + 8) & 0x7FFF];
            row |= g_spread[high & 0xFF] << 2 | g_spread[high >> 8] << 3;
        }
        any |= row;
        const uint8 *place = g_morton[y];
        for (int x = 0; x < 8; x++) {
            uint32 value = row >> (flips & 1 ? 7 - x : x) * 4 & 15;
            to[place[x]] = value ? colours[value] : 0;
        }
    }
    return any != 0;
}

/* ---- backgrounds ---------------------------------------------------------------- */

typedef struct Background {
    bool valid, both_valid;
    uint32 map, tiles;
    uint16 entry[MAP_TILES];
    uint8 filled[MAP_TILES];  /* bit 0: something in the low texture's cell; bit 1: in the high's */
    int count[2];
} Background;
static Background g_backgrounds[BACKGROUNDS];

static void UpdateBackground(Picture *pic, const PpuRegs *r, int layer, bool both) {
    Background *bg = &g_backgrounds[layer];
    const uint32 map = MapAddress(r, layer), tiles = TilesAddress(r, layer);
    const int planes = layer < 2 ? 4 : 2;
    bool all = !bg->valid || bg->tiles != tiles, all_both = both && (all || !bg->both_valid);
    if (!all && !all_both && bg->map == map && !g_any_unit && !g_any_group)
        return;
    for (int i = 0; i < MAP_TILES; i++) {
        uint16 entry = g_ppu->vram[(map + (uint32)i) & 0x7FFF];
        const uint32 at = tiles + (uint32)(entry & 0x3FF) * (uint32)(planes * 4);
        const int palette = (entry >> 10 & 7) << planes;
        bool changed = all || entry != bg->entry[i] || (g_any_unit && TileChanged(at, planes)) ||
                       (g_any_group && PaletteChanged(palette, planes));
        if (!changed && !all_both)
            continue;
        bg->entry[i] = entry;
        const int high = entry >> 13 & 1, flips = entry >> 14;
        uint8 was = all ? 0 : bg->filled[i], now = 0;
        if (changed) {
            if (DrawTile(Cell(pic, layer * 2 + high, i), at, planes, g_colours + palette, flips))
                now = (uint8)(1 << high);
            if (all || (was >> !high & 1))
                memset(Cell(pic, layer * 2 + !high, i), 0, TILE_PIXELS * 2);
            bg->filled[i] = now;
            bg->count[0] += (now & 1) - (was & 1);
            bg->count[1] += (now >> 1) - (was >> 1);
        }
        if (both)
            DrawTile(Cell(pic, PIC_TEX_BG3_BOTH, i), at, planes, g_colours + palette, flips);
    }
    bg->valid = true;
    bg->map = map;
    bg->tiles = tiles;
    if (layer == 2)
        bg->both_valid = both;
}

/* A layer's texture as the screen shows it with the mosaic effect on: each square is its top left
 * pixel's colour all over. */
static void DrawMosaic(Picture *pic, const PpuRegs *r, int layer, int texture, int to) {
    const uint16 *from = pic->textures[texture];
    const int size = (r->mosaic >> 4) + 1;
    uint16 line[PIC_WIDTH];
    for (int y = 0; y < PIC_HEIGHT; y++) {
        /* (squares are counted from line 0, which is never seen: the first row is line 1) */
        if (y == 0 || (y + 1) % size == 0) {
            const int v = (y + 1 - (y + 1) % size + r->vScroll[layer]) & 0xFF;
            for (int x = 0; x < PIC_WIDTH; x += size) {
                int u = (x + r->hScroll[layer]) & 0xFF;
                uint16 texel = from[((v >> 3) * 32 + (u >> 3)) * TILE_PIXELS + g_morton[v & 7][u & 7]];
                for (int i = x; i < x + size && i < PIC_WIDTH; i++)
                    line[i] = texel;
            }
        }
        uint16 *cells = pic->textures[to] + (y >> 3) * 32 * TILE_PIXELS;
        const uint8 *place = g_morton[y & 7];
        for (int x = 0; x < PIC_WIDTH; x += 8, cells += TILE_PIXELS) {
            for (int i = 0; i < 8; i++)
                cells[place[i]] = line[x + i];
        }
    }
    pic->written[to].from = 0;
    pic->written[to].to = PIC_HEIGHT * PIC_WIDTH * 2;
}

/* ---- sprites' tiles ------------------------------------------------------------- */

static uint16 g_slot_of[SPRITE_KEYS], g_key_of[SPRITE_SLOTS];
static uint8 g_slot_empty[SPRITE_SLOTS];  /* nothing in it, so nothing to draw */
static uint32 g_slot_used[SPRITE_SLOTS];  /* the frame it was last used */
static uint32 g_frame;
static int g_next_slot;
static int g_sprite_base = -1;

static uint32 SpriteTileAddress(const PpuRegs *r, int key) {
    int tile = key >> 3;
    return SpriteTilesAddress(r, tile >> 8) + (uint32)(tile & 0xFF) * 16;
}

static void ForgetSlot(int slot) {
    if (g_key_of[slot] != NO_SLOT)
        g_slot_of[g_key_of[slot]] = NO_SLOT;
    g_key_of[slot] = NO_SLOT;
}

static void UpdateSpriteTiles(const PpuRegs *r) {
    bool all = g_sprite_base != (r->obsel & 0x1F);
    if (!all && !g_any_unit && !g_any_group)
        return;
    g_sprite_base = r->obsel & 0x1F;
    if (all)
        memset(g_slot_of, 0xFF, sizeof(g_slot_of));
    for (int slot = 0; slot < SPRITE_SLOTS; slot++) {
        int key = g_key_of[slot];
        if (all)
            g_key_of[slot] = NO_SLOT;
        else if (key != NO_SLOT &&
                 (TileChanged(SpriteTileAddress(r, key), 4) || PaletteChanged(128 + (key & 7) * 16, 4)))
            ForgetSlot(slot);
    }
}

/* The slot for a tile in a palette, or -1 if every one is in use this frame. */
static int SpriteSlot(Picture *pic, const PpuRegs *r, int key) {
    int slot = g_slot_of[key];
    if (slot == NO_SLOT) {
        int tries = 0;
        while (g_key_of[g_next_slot] != NO_SLOT && g_slot_used[g_next_slot] == g_frame) {
            if (++tries == SPRITE_SLOTS)
                return -1;
            g_next_slot = (g_next_slot + 1) % SPRITE_SLOTS;
        }
        slot = g_next_slot;
        g_next_slot = (g_next_slot + 1) % SPRITE_SLOTS;
        ForgetSlot(slot);
        g_slot_of[key] = (uint16)slot;
        g_key_of[slot] = (uint16)key;
        g_slot_empty[slot] = !DrawTile(Cell(pic, PIC_TEX_SPRITES, slot), SpriteTileAddress(r, key), 4,
                                       g_colours + 128 + (key & 7) * 16, 0);
    }
    g_slot_used[slot] = g_frame;
    return slot;
}

/* ---- rectangles ------------------------------------------------------------------ */

typedef struct Box {
    int x0, y0, x1, y1;
} Box;

/* The fixed colour and the brightness, as a vertex has them. */
typedef struct Tint {
    uint8 r, g, b, a;
} Tint;

static Tint TintFor(const PpuRegs *r, bool maths) {
    uint16 c = maths ? r->fixedColor : 0;
    int red = c & 31, green = c >> 5 & 31, blue = c >> 10 & 31;
    return (Tint){(uint8)(red << 3 | red >> 2), (uint8)(green << 3 | green >> 2), (uint8)(blue << 3 | blue >> 2),
                  (uint8)((r->inidisp & 15) * 17)};
}

/* Starts a new draw if the state isn't the last one's. */
static bool Begin(Picture *pic, int texture, int flags) {
    PicDraw *last = pic->draw_count ? &pic->draws[pic->draw_count - 1] : NULL;
    if (last && last->texture == texture && last->flags == flags)
        return true;
    if (last && !last->count)
        pic->draw_count--;
    if (pic->draw_count == PIC_MAX_DRAWS)
        return false;
    pic->draws[pic->draw_count++] = (PicDraw){(uint8)texture, (uint8)flags, (uint16)pic->rects, 0};
    return true;
}

/* box on the picture; u, v the texel at its top left; du, dv 1, or -1 to go backwards. */
static bool Add(Picture *pic, Box box, int z, int u, int v, int du, int dv, int bg3_x, int bg3_y, Tint tint) {
    if (pic->rects == PIC_MAX_RECTS)
        return false;
    PicVertex *to = pic->vertices + pic->rects * 4;
    const int width = box.x1 - box.x0, height = box.y1 - box.y0;
    for (int corner = 0; corner < 4; corner++, to++) {
        int right = corner & 1 ? width : 0, down = corner & 2 ? height : 0;
        to->x = (int16)(box.x0 + right);
        to->y = (int16)(box.y0 + down);
        to->z = (int16)z;
        to->unused = 0;
        to->u0 = (int16)(u + right * du);
        to->v0 = (int16)(v + down * dv);
        to->u1 = (int16)(box.x0 + right + bg3_x);
        to->v1 = (int16)(box.y0 + down + bg3_y);
        to->r = tint.r;
        to->g = tint.g;
        to->b = tint.b;
        to->a = tint.a;
    }
    pic->rects++;
    pic->draws[pic->draw_count - 1].count++;
    return true;
}

static bool AddSprite(Picture *pic, const PpuRegs *r, const Sprite *s, const Spans *spans, int top, int bottom) {
    const int depth = LayerDepth(r, LAYER_SPRITES, s->priority);
    const Tint tint = TintFor(r, (r->cgadsub & 0x10) && s->palette >= 4);
    /* Off the bottom comes back at the top. */
    for (int sy = s->y; sy > -s->size; sy -= 256) {
        if (sy >= bottom || sy + s->size <= top)
            continue;
        for (int row = 0; row < s->size; row += 8) {
            int y = sy + row, y0 = y > top ? y : top, y1 = y + 8 < bottom ? y + 8 : bottom;
            if (y0 >= y1)
                continue;
            int tile_row = (s->flip_y ? s->size - 8 - row : row) >> 3;
            for (int column = 0; column < s->size; column += 8) {
                int x = s->x + column;
                if (x <= -8 || x >= PIC_WIDTH)
                    continue;
                int tile_column = (s->flip_x ? s->size - 8 - column : column) >> 3;
                int tile = ((s->tile + tile_row * 16) & 0xF0) | ((s->tile + tile_column) & 15);
                int slot = SpriteSlot(pic, r, (tile | s->second << 8) << 3 | s->palette);
                if (slot < 0)
                    return false;
                if (g_slot_empty[slot])
                    continue;
                for (int i = 0; i < spans->count; i++) {
                    int x0 = x > spans->at[i].from ? x : spans->at[i].from;
                    int x1 = x + 8 < spans->at[i].to ? x + 8 : spans->at[i].to;
                    if (x0 >= x1)
                        continue;
                    int u = (slot & 31) * 8 + (s->flip_x ? 8 - (x0 - x) : x0 - x);
                    int v = (slot >> 5) * 8 + (s->flip_y ? 8 - (y0 - y) : y0 - y);
                    if (!Add(pic, (Box){x0, y0, x1, y1}, depth, u, v, s->flip_x ? -1 : 1, s->flip_y ? -1 : 1, 0, 0, tint))
                        return false;
                }
            }
        }
    }
    return true;
}

/* ---- a frame ---------------------------------------------------------------------- */

/* The layers on either screen that have something to show. */
static unsigned LayersOn(const PpuRegs *r) { return (r->screenEnabled[0] | r->screenEnabled[1]) & 0x17; }

static bool CanBuild(const PpuRegs *r) {
    if ((r->bgmode & 7) != 1)
        return false;
    for (int layer = 0; layer < BACKGROUNDS; layer++) {
        if ((LayersOn(r) >> layer & 1) && ((r->bgXsc[layer] & 3) || (r->bgmode >> (4 + layer) & 1)))
            return false;
    }
    if (r->cgadsub & 0x3F) {
        /* Adding, whole, everywhere; from the subscreen only BG3. */
        if ((r->cgadsub & 0xC0) || (r->cgwsel & 0xF0))
            return false;
        if ((r->cgwsel & 2) && (r->screenEnabled[1] & 0x1F) &&
            ((r->screenEnabled[1] & 0x1B) || (r->screenWindowed[1] & 4) || MosaicOn(r, 2)))
            return false;
    }
    return true;
}

static bool SameTiles(const PpuRegs *a, const PpuRegs *b) {
    return a->bgXsc[0] == b->bgXsc[0] && a->bgXsc[1] == b->bgXsc[1] && a->bgXsc[2] == b->bgXsc[2] &&
           a->bgTileAdr == b->bgTileAdr && a->obsel == b->obsel;
}

/* A mosaic is made once for the whole screen, so it has to be the same all the way down. */
static bool SameMosaic(const PpuRegs *a, const PpuRegs *b) {
    if (a->mosaic != b->mosaic)
        return false;
    for (int layer = 0; layer < BACKGROUNDS; layer++) {
        if (MosaicOn(a, layer) && (a->hScroll[layer] != b->hScroll[layer] || a->vScroll[layer] != b->vScroll[layer]))
            return false;
    }
    return true;
}

bool PictureBuild(Picture *pic) {
    static bool tables;
    if (!tables) {
        tables = true;
        MakeTables();
        memset(g_key_of, 0xFF, sizeof(g_key_of));
        memset(g_slot_of, 0xFF, sizeof(g_slot_of));
    }
    int band_count;
    const RtBand *bands = RtBands(&band_count);
    const PpuRegs *first = NULL;
    unsigned layers = 0;
    bool adds_bg3 = false;

    g_frame++;
    pic->rects = pic->draw_count = pic->tiles_written = 0;
    for (int i = 0; i < PIC_TEX_COUNT; i++) {
        pic->written[i].from = PIC_TEXTURE_BYTES;
        pic->written[i].to = 0;
    }
    for (int b = 0; b < band_count; b++) {
        const PpuRegs *r = &bands[b].regs;
        if (Blank(r))
            continue;
        if (!CanBuild(r) || (first && (!SameTiles(first, r) || !SameMosaic(first, r))))
            return false;
        first = first ? first : r;
        layers |= r->screenEnabled[0];
        adds_bg3 |= (r->cgadsub & 0x3F) && (r->cgwsel & 2) && (r->screenEnabled[1] & 4);
    }
    if (!first)
        return true;

    FindChanges();
    for (int layer = 0; layer < BACKGROUNDS; layer++) {
        bool both = layer == 2 && adds_bg3;
        if ((layers >> layer & 1) || both)
            UpdateBackground(pic, first, layer, both);
        else
            g_backgrounds[layer].valid = false;
    }
    UpdateSpriteTiles(first);
    uint16 backdrop = g_ppu->cgram[0];
    for (int c = 0; c < 3; c++) {
        int value = backdrop >> c * 5 & 31;
        pic->backdrop[c] = (uint8)(value << 3 | value >> 2);
    }

    /* Sprites first, and in the list's order across all the bands. */
    if (layers & 0x10) {
        Spans spans[RT_MAX_BANDS];
        for (int b = 0; b < band_count; b++) {
            LayerSpans(&bands[b].regs, LAYER_SPRITES, 0, &spans[b]);
            if (Blank(&bands[b].regs))
                spans[b].count = 0;
        }
        for (int i = 0; i < 128; i++) {
            Sprite s = SpriteAt(first, g_ppu->oam, i);
            if (s.x <= -s.size || (s.y >= PIC_HEIGHT && s.y + s.size <= 256))
                continue;
            for (int b = 0; b < band_count; b++) {
                const PpuRegs *r = &bands[b].regs;
                bool bg3 = (r->cgadsub & 0x10) && s.palette >= 4 && (r->cgwsel & 2) && (r->screenEnabled[1] & 4);
                if (!spans[b].count)
                    continue;
                if (bg3)
                    return false;
                if (!Begin(pic, PIC_TEX_SPRITES, PIC_SPRITES) ||
                    !AddSprite(pic, r, &s, &spans[b], bands[b].row, b + 1 < band_count ? bands[b + 1].row : PIC_HEIGHT))
                    return false;
            }
        }
    }

    int mosaics = PIC_TEX_MOSAIC;
    for (int texture = 0; texture <= PIC_TEX_BG3_HIGH + 1; texture++) {
        const int layer = texture > PIC_TEX_BG3_HIGH ? LAYER_BACKDROP : texture / 2;
        if (layer != LAYER_BACKDROP && (!(layers >> layer & 1) || !g_backgrounds[layer].count[texture & 1]))
            continue;
        const bool mosaic = layer != LAYER_BACKDROP && MosaicOn(first, layer);
        if (mosaic) {
            if (mosaics == PIC_TEX_MOSAIC_END)
                return false;
            DrawMosaic(pic, first, layer, texture, mosaics++);
        }
        for (int b = 0; b < band_count; b++) {
            const PpuRegs *r = &bands[b].regs;
            const int top = bands[b].row, bottom = b + 1 < band_count ? bands[b + 1].row : PIC_HEIGHT;
            if (Blank(r))
                continue;
            const bool maths = r->cgadsub >> layer & 1;
            const bool bg3 = maths && (r->cgwsel & 2) && (r->screenEnabled[1] & 4);
            Spans spans = {1, {{0, PIC_WIDTH}}};
            int depth = 0, scroll_x = 0, scroll_y = 0;
            if (layer != LAYER_BACKDROP) {
                LayerSpans(r, layer, 0, &spans);
                depth = LayerDepth(r, layer, texture & 1);
                scroll_x = mosaic ? 0 : r->hScroll[layer];
                scroll_y = mosaic ? 0 : r->vScroll[layer] + 1;  /* the chip's first row is line 1 */
            }
            for (int i = 0; i < spans.count; i++) {
                Box box = {spans.at[i].from, top, spans.at[i].to, bottom};
                if (!Begin(pic, layer == LAYER_BACKDROP ? PIC_TEX_BG1_LOW : mosaic ? mosaics - 1 : texture,
                           (layer == LAYER_BACKDROP ? PIC_BACKDROP : 0) | (bg3 ? PIC_ADD_BG3 : 0)) ||
                    !Add(pic, box, depth, (box.x0 + scroll_x) & 0xFF, (top + scroll_y) & 0xFF, 1, 1,
                         r->hScroll[2] & 0xFF, (r->vScroll[2] + 1) & 0xFF, TintFor(r, maths)))
                    return false;
            }
        }
    }
    return true;
}
