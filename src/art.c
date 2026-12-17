/* English over the Japanese in the game's pictures: signs, the poster, the logo.
 *
 * Pictures are packed in the ROM, so this works on what they unpack to in VRAM. A rule in
 * translation/<language>/art.txt names a rectangle of the screen and a hash of how it
 * looks with the Japanese in it. Whenever a frame shows exactly that, the text is drawn
 * over it. A hash is only a number, so no ROM art is in the repo, and since VRAM is
 * in save states, a loaded state either has the text already or gets it again.
 *
 * Tiles used in more than one place would change everywhere, which is why a rule's hash
 * covers only the rectangle it means to change.
 */
#include "art.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common_rtl.h"
#include "cpu_state.h"
#include "font.h"
#include "snes/ppu.h"
#include "text.h"
#include "title.h"

enum {
    MAX_RULES = 64,
    MAX_TEXT = 96,
    TILE_PIXELS = 8,
    WORDS_PER_PLANE_PAIR = 8,
    LINE_GAP = 1,
    /* A picture arrives over several frames: wait until it has stopped changing. */
    STEADY_FRAMES = 8,
    TINY_SPACE = 2,
};

typedef struct Rule {
    int layer, x, y, w, h;
    uint32 hash;
    bool tiny;
    bool big;   /* the text font at twice the size */
    bool map;   /* x and y are in the layer's own space, so a picture that pans keeps its rule */
    bool fill;  /* cover the Japanese first: off where the picture carries on behind it */
    bool logo;  /* the title card: the logo, then a line under it, over a see-through layer */
    char text[MAX_TEXT];
} Rule;

static Rule g_rules[MAX_RULES];
static int g_steady[MAX_RULES];
static uint32 g_palettes[MAX_RULES];  /* hash of each rule's palettes last frame */

/* What the last look at each rule's rectangle found, which holds while the picture does: see
 * ArtPictureHeld. */
typedef struct Look {
    bool hashed, sound;  /* hash is known; a drawn rule's tiles are as it left them */
    uint32 hash;
    uint32 palettes;     /* a bit for each palette in the rectangle, or 0 if not looked up */
} Look;
static Look g_looks[MAX_RULES];
static bool g_held;

static void ForgetLooks(void) { memset(g_looks, 0, sizeof(g_looks)); }

/* What a drawn rule took, so that it can tell when the game writes into one of its tiles. */
enum { MAX_CELLS = 26 * 19, MAX_TILE_WORDS = 32 };
typedef struct Drawn {
    bool active;
    int paper, ink;
    uint32 palettes;                /* the rule's palettes when it was drawn */
    int cells;
    uint16 entry_at[MAX_CELLS];     /* map word of each cell */
    uint16 tile[MAX_CELLS];         /* the tile it was given */
    uint16 words[MAX_CELLS][MAX_TILE_WORDS];  /* what was left in it */
    int ox, oy, ow, oh;             /* the cells' area on screen, and the picture there before */
    uint16 *before;
} Drawn;
static Drawn g_drawn[MAX_RULES];
static bool g_banned[1024];         /* tiles the game turned out to use */
static int g_rule_count;

typedef struct TileSpot {
    uint16 base;     /* first word of the tile */
    int px, py;
    int step;        /* px of the next pixel to the right, less this one: -1 in a mirrored tile */
    int planes;
    int palette;
} TileSpot;

static int LayerBpp(int layer) {
    static const uint8 kBpp[8][4] = {{2, 2, 2, 2}, {4, 4, 2, 0}, {4, 4, 0, 0}, {8, 4, 0, 0},
                                     {8, 2, 0, 0}, {4, 2, 0, 0}, {4, 0, 0, 0}, {8, 0, 0, 0}};
    return kBpp[g_ppu->bgmode & 7][layer];
}

static TileSpot SpotAt(int layer, int x, int y) {
    const Ppu *ppu = g_ppu;
    int sc = ppu->bgXsc[layer];
    int bx = (x + ppu->hScroll[layer]) & (sc & 1 ? 511 : 255);
    int by = (y + ppu->vScroll[layer]) & (sc & 2 ? 511 : 255);
    uint32 map = (uint32)(sc & 0xFC) << 8;
    if (bx >= 256)
        map += 0x400;
    if (by >= 256)
        map += sc & 1 ? 0x800 : 0x400;
    uint16 entry = ppu->vram[(map + (by >> 3 & 31) * 32 + (bx >> 3 & 31)) & 0x7FFF];
    int bpp = LayerBpp(layer);
    uint32 tiles = (uint32)(ppu->bgTileAdr >> (layer * 4) & 15) << 12;
    TileSpot spot;
    spot.base = (uint16)((tiles + (entry & 0x3FF) * (uint32)(bpp * 4)) & 0x7FFF);
    spot.px = entry & 0x4000 ? 7 - (bx & 7) : bx & 7;
    spot.step = entry & 0x4000 ? -1 : 1;
    spot.py = entry & 0x8000 ? 7 - (by & 7) : by & 7;
    spot.planes = bpp;
    spot.palette = entry >> 10 & 7;
    return spot;
}

static int GetPixel(int layer, int x, int y) {
    TileSpot s = SpotAt(layer, x, y);
    int value = 0;
    for (int plane = 0; plane < s.planes; plane += 2) {
        uint16 word = g_ppu->vram[(s.base + s.py + plane / 2 * WORDS_PER_PLANE_PAIR) & 0x7FFF];
        value |= (word >> (7 - s.px) & 1) << plane;
        value |= (word >> (15 - s.px) & 1) << (plane + 1);
    }
    return value;
}

static void PutPixel(int layer, int x, int y, int value) {
    TileSpot s = SpotAt(layer, x, y);
    for (int plane = 0; plane < s.planes; plane += 2) {
        uint16 *word = &g_ppu->vram[(s.base + s.py + plane / 2 * WORDS_PER_PLANE_PAIR) & 0x7FFF];
        uint16 low = (uint16)(1 << (7 - s.px)), high = (uint16)(1 << (15 - s.px));
        *word = (uint16)((*word & ~(low | high)) | (value >> plane & 1 ? low : 0) | (value >> (plane + 1) & 1 ? high : 0));
    }
}

/* A tile's row at a time: a 3DS can't look each pixel up from scratch every frame. */
static uint32 HashRect(int layer, int x, int y, int w, int h) {
    uint32 hash = 2166136261u;
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w;) {
            const TileSpot s = SpotAt(layer, x + i, y + j);
            uint32 words[4] = {0};
            for (int pair = 0; pair < s.planes / 2; pair++)
                words[pair] = g_ppu->vram[(s.base + s.py + pair * WORDS_PER_PLANE_PAIR) & 0x7FFF];
            for (int px = s.px; px >= 0 && px < TILE_PIXELS && i < w; px += s.step, i++) {
                uint32 value = 0;
                for (int pair = 0; pair < s.planes / 2; pair++) {
                    uint32 bits = words[pair] >> (7 - px);
                    value |= ((bits & 1) | (bits >> 7 & 2)) << pair * 2;
                }
                hash = (hash ^ value) * 16777619u;
            }
        }
    }
    return hash;
}

static int Luminance(int colour) {
    int r = colour & 31, g = colour >> 5 & 31, b = colour >> 10 & 31;
    return 2 * r + 5 * g + b;
}

static int ColourAt(int layer, int x, int y) {
    TileSpot spot = SpotAt(layer, x, y);
    int base = spot.planes == 8 ? 0 : spot.palette << spot.planes;
    return g_ppu->cgram[(base + GetPixel(layer, x, y)) & 255] & 0x7FFF;
}

/* The commonest colour in the rectangle is the sign, and the colour that stands out from it
 * most, of those that take up a real share of the rectangle, is what the Japanese was in.
 * Colours, not colour numbers: neighbouring tiles can use different palettes. */
static void SignColours(const Rule *rule, int *paper, int *ink) {
    enum { MAX_SEEN = 64 };
    int colours[MAX_SEEN], counts[MAX_SEEN], seen = 0;
    for (int j = 0; j < rule->h; j++) {
        for (int i = 0; i < rule->w; i++) {
            int c = ColourAt(rule->layer, rule->x + i, rule->y + j), k = 0;
            while (k < seen && colours[k] != c)
                k++;
            if (k == seen) {
                if (seen == MAX_SEEN)
                    continue;
                colours[seen] = c;
                counts[seen++] = 0;
            }
            counts[k]++;
        }
    }
    int p = 0;
    for (int k = 1; k < seen; k++) {
        if (counts[k] > counts[p])
            p = k;
    }
    *paper = seen ? colours[p] : 0;
    /* The commonest of the colours that stand well apart from the paper. */
    int widest = 0;
    for (int k = 0; k < seen; k++) {
        int contrast = abs(Luminance(colours[k]) - Luminance(*paper));
        if (contrast > widest)
            widest = contrast;
    }
    *ink = *paper;
    int most = 0;
    for (int k = 0; k < seen; k++) {
        if (k != p && abs(Luminance(colours[k]) - Luminance(*paper)) * 2 >= widest && counts[k] > most) {
            most = counts[k];
            *ink = colours[k];
        }
    }
}

static int Distance(int a, int b) {
    int dr = (a & 31) - (b & 31), dg = (a >> 5 & 31) - (b >> 5 & 31), db = (a >> 10 & 31) - (b >> 10 & 31);
    return dr * dr + dg * dg + db * db;
}

/* How well a palette can show a colour: the distance to its nearest entry. */
static int PaletteMiss(int base, int count, int colour) {
    int best = 1 << 30;
    for (int v = 1; v < count; v++) {
        int d = Distance(g_ppu->cgram[(base + v) & 255], colour);
        if (d < best)
            best = d;
    }
    return best;
}

/* The colour number nearest to `colour` in one palette. A picture has few colours, so each answer
 * is kept until the next drawing, when the palettes may have changed. */
static struct {
    uint32 key;
    int value;
} g_nearest[512];

static int NearestValue(int planes, int base, int colour) {
    const uint32 key = 1u << 31 | (uint32)planes << 24 | (uint32)base << 16 | (uint32)(colour & 0x7FFF);
    const uint32 at = (key * 2654435761u) >> 23;
    if (g_nearest[at].key == key)
        return g_nearest[at].value;
    int best = 0, best_distance = 1 << 30;
    for (int v = 1; v < 1 << planes; v++) {
        int distance = Distance(g_ppu->cgram[(base + v) & 255], colour);
        if (distance < best_distance) {
            best_distance = distance;
            best = v;
        }
    }
    g_nearest[at].key = key;
    g_nearest[at].value = best;
    return best;
}

/* Puts the colour nearest to `colour` that this pixel's tile can show. */
static void PutColour(int layer, int x, int y, int colour) {
    TileSpot spot = SpotAt(layer, x, y);
    PutPixel(layer, x, y, NearestValue(spot.planes, spot.planes == 8 ? 0 : spot.palette << spot.planes, colour));
}

/* Colours as seen, a row at a time and each tile looked up once, as the title card is thousands of
 * pixels. See-through pixels (colour number 0) are kept apart from real colours. */
enum { SEE_THROUGH = 0xFFFF };

static void ReadRow(int layer, int x, int y, int w, uint16 *seen) {
    for (int i = 0; i < w;) {
        const TileSpot s = SpotAt(layer, x + i, y);
        const int base = s.planes == 8 ? 0 : s.palette << s.planes;
        uint32 words[4] = {0};
        for (int pair = 0; pair < s.planes / 2; pair++)
            words[pair] = g_ppu->vram[(s.base + s.py + pair * WORDS_PER_PLANE_PAIR) & 0x7FFF];
        for (int px = s.px; px >= 0 && px < TILE_PIXELS && i < w; px += s.step, i++) {
            int value = 0;
            for (int pair = 0; pair < s.planes / 2; pair++) {
                uint32 bits = words[pair] >> (7 - px);
                value |= (int)((bits & 1) | (bits >> 7 & 2)) << pair * 2;
            }
            seen[i] = value ? g_ppu->cgram[(base + value) & 255] & 0x7FFF : SEE_THROUGH;
        }
    }
}

static void WriteRow(int layer, int x, int y, int w, const uint16 *seen) {
    for (int i = 0; i < w;) {
        const TileSpot s = SpotAt(layer, x + i, y);
        const int base = s.planes == 8 ? 0 : s.palette << s.planes;
        uint32 clear = 0, set[4] = {0};
        for (int px = s.px; px >= 0 && px < TILE_PIXELS && i < w; px += s.step, i++) {
            uint32 value = seen[i] == SEE_THROUGH ? 0 : (uint32)NearestValue(s.planes, base, seen[i]);
            clear |= 0x0101u << (7 - px);
            for (int pair = 0; pair < s.planes / 2; pair++, value >>= 2)
                set[pair] |= ((value & 1) | (value & 2) << 7) << (7 - px);
        }
        for (int pair = 0; clear && pair < s.planes / 2; pair++) {
            uint16 *word = &g_ppu->vram[(s.base + s.py + pair * WORDS_PER_PLANE_PAIR) & 0x7FFF];
            *word = (uint16)((*word & ~clear) | set[pair]);
        }
    }
}

static bool TileIsBlank(uint32 base, int words) {
    for (int w = 0; w < words; w++) {
        if (g_ppu->vram[(base + (uint32)w) & 0x7FFF])
            return false;
    }
    return true;
}

/* Of the palettes the rectangle's tiles use, the one that shows paper and ink best. */
static int BestPalette(const Rule *rule, const Drawn *drawn) {
    const int layer = rule->layer, bpp = LayerBpp(layer);
    int best_palette = 0, best_miss = 1 << 30;
    unsigned seen = 0;
    for (int j = 0; j < rule->h && bpp < 8; j += 4) {
        for (int i = 0; i < rule->w; i += 4) {
            int palette = SpotAt(layer, rule->x + i, rule->y + j).palette;
            if (seen >> palette & 1)
                continue;
            seen |= 1u << palette;
            int base = palette << bpp, count = 1 << bpp;
            int miss = PaletteMiss(base, count, drawn->paper) + PaletteMiss(base, count, drawn->ink);
            if (miss < best_miss) {
                best_miss = miss;
                best_palette = palette;
            }
        }
    }
    return best_palette;
}

/* Gives each tile of the rectangle a free one of its own, with nothing drawn in it yet. */
static bool MakeTilesPrivate(const Rule *rule, Drawn *drawn) {
    enum { TILE_COUNT = 1024, MAP_SCREEN_WORDS = 0x400, TILE_BANK_WORDS = 0x1000 };
    const int layer = rule->layer, bpp = LayerBpp(layer), tile_words = bpp * 4;
    const uint32 tiles = (uint32)(g_ppu->bgTileAdr >> (layer * 4) & 15) << 12;
    static bool taken[TILE_COUNT];
    memset(taken, 0, sizeof(taken));
    /* Whatever any layer's map names, in any screen of it. */
    for (int l = 0; l < 3; l++) {
        if (!LayerBpp(l))
            continue;
        int sc = g_ppu->bgXsc[l];
        uint32 map = (uint32)(sc & 0xFC) << 8;
        int words = MAP_SCREEN_WORDS * (sc & 1 ? 2 : 1) * (sc & 2 ? 2 : 1);
        int other_bpp = LayerBpp(l);
        uint32 other = (uint32)(g_ppu->bgTileAdr >> (l * 4) & 15) << 12;
        for (int w = 0; w < words; w++) {
            uint16 entry = g_ppu->vram[(map + (uint32)w) & 0x7FFF];
            uint32 start = other + (uint32)(entry & 0x3FF) * (uint32)(other_bpp * 4);
            for (int part = 0; part < other_bpp * 4; part += tile_words) {
                uint32 at = (start + (uint32)part - tiles) & 0x7FFF;
                if (at / (uint32)tile_words < TILE_COUNT)
                    taken[at / (uint32)tile_words] = true;
            }
        }
        /* The text layer draws its letters into its tiles as it goes, so all of them are spoken for. */
        if (l == 2 && l != layer) {
            for (uint32 w = 0; w < 0x2000; w += (uint32)tile_words) {
                uint32 at = (other + w - tiles) & 0x7FFF;
                if (at / (uint32)tile_words < TILE_COUNT)
                    taken[at / (uint32)tile_words] = true;
            }
        }
        /* The map itself can sit in this layer's tile range. */
        for (int w = 0; w < words; w += tile_words) {
            uint32 at = (map + (uint32)w - tiles) & 0x7FFF;
            if (at / (uint32)tile_words < TILE_COUNT)
                taken[at / (uint32)tile_words] = true;
        }
    }
    /* Sprites' tiles. */
    for (int page = 0; page < 2; page++) {
        uint32 obj = (uint32)(page ? PPU_objTileAdr2(g_ppu) : PPU_objTileAdr1(g_ppu));
        for (int w = 0; w < TILE_BANK_WORDS; w += tile_words) {
            uint32 at = (obj + (uint32)w - tiles) & 0x7FFF;
            if (at / (uint32)tile_words < TILE_COUNT)
                taken[at / (uint32)tile_words] = true;
        }
    }
    for (int t = 0; t < TILE_COUNT; t++)
        taken[t] |= g_banned[t];
    const int hs = g_ppu->hScroll[layer], vs = g_ppu->vScroll[layer];
    const int first_tx = (rule->x + hs) >> 3, last_tx = (rule->x + rule->w - 1 + hs) >> 3;
    const int first_ty = (rule->y + vs) >> 3, last_ty = (rule->y + rule->h - 1 + vs) >> 3;
    int spare = 0;
    for (int t = 0; t < TILE_COUNT; t++)
        spare += !taken[t];
    if (spare < (last_tx - first_tx + 1) * (last_ty - first_ty + 1))
        return false;
    const int best_palette = BestPalette(rule, drawn);
    drawn->cells = 0;
    int next;
    /* Where each pass below has got to: a tile it has turned down stays so. */
    int from[2] = {TILE_COUNT - 1, TILE_COUNT - 1};
    /* Walk the layer's own tile grid: a scrolled layer's tiles don't line up with the screen's. */
    for (int ty = first_ty; ty <= last_ty; ty++) {
        for (int tx = first_tx; tx <= last_tx; tx++) {
            const int sx = tx * 8 - hs, sy = ty * 8 - vs;  /* the tile's corner on screen */
            /* An empty tile first: one with old picture in it may be about to be used again. */
            next = -1;
            for (int pass = 0; pass < 2 && next < 0; pass++) {
                for (; from[pass] >= 0 && next < 0; from[pass]--) {
                    const int t = from[pass];
                    if (!taken[t] && (pass || TileIsBlank(tiles + (uint32)t * (uint32)tile_words, tile_words)))
                        next = t;
                }
            }
            if (next < 0)
                return false;
            taken[next] = true;
            int sc = g_ppu->bgXsc[layer];
            int bx = (tx * 8) & (sc & 1 ? 511 : 255);
            int by = (ty * 8) & (sc & 2 ? 511 : 255);
            uint32 map = (uint32)(sc & 0xFC) << 8;
            if (bx >= 256)
                map += 0x400;
            if (by >= 256)
                map += sc & 1 ? 0x800 : 0x400;
            uint16 *entry = &g_ppu->vram[(map + (by >> 3 & 31) * 32 + (bx >> 3 & 31)) & 0x7FFF];
            int keep = *entry & 0x3C00;
            bool inside = sx >= rule->x && sy >= rule->y && sx + 8 <= rule->x + rule->w && sy + 8 <= rule->y + rule->h;
            if (inside && bpp < 8)
                keep = (keep & 0x2000) | best_palette << 10;
            *entry = (uint16)(keep | next);
            if (drawn->cells < MAX_CELLS) {
                drawn->entry_at[drawn->cells] = (uint16)(entry - g_ppu->vram);
                drawn->tile[drawn->cells] = (uint16)next;
                drawn->cells++;
            }
        }
    }
    return true;
}

static int Advance(const Rule *rule, char c) {
    if (rule->tiny)
        return c == ' ' ? TINY_SPACE : TEXT_TINY_COLUMNS + 1;
    const Glyph *glyph = FontGlyph((uint8)c);
    return glyph ? FontAdvance(glyph) : 0;
}

static uint32 TileBase(int layer, int tile) {
    uint32 tiles = (uint32)(g_ppu->bgTileAdr >> (layer * 4) & 15) << 12;
    return (tiles + (uint32)tile * (uint32)(LayerBpp(layer) * 4)) & 0x7FFF;
}

static void Remember(const Rule *rule, Drawn *drawn) {
    for (int c = 0; c < drawn->cells; c++) {
        for (int w = 0; w < LayerBpp(rule->layer) * 4; w++)
            drawn->words[c][w] = g_ppu->vram[(TileBase(rule->layer, drawn->tile[c]) + (uint32)w) & 0x7FFF];
    }
    drawn->active = true;
}

/* The logo's main colours, which pick the palette for the tiles it covers. */
enum { LOGO_PAPER = 31 << 10 | 25 << 5 | 18, LOGO_INK = 31 << 10 | 31 << 5 | 31 };

enum { CARD_W = 256, CARD_H = 224, NO_CARD = 0xFFFE /* a pixel with nothing of the card in it */ };

/* The title card: the English logo and the line under it, as the title screen draws them, in the
 * game's colours. Drawn once for each text, as it's slow: while it fades in, only the palette it's
 * matched to changes. top and bottom are its first and last rows with anything in them. */
static const uint16 *LogoCard(const char *rule_text, int *top, int *bottom) {
    static uint16 card[CARD_W * CARD_H];
    static char drawn_text[MAX_TEXT];
    static int first_row, last_row;
    *top = first_row;
    *bottom = last_row;
    if (strcmp(drawn_text, rule_text) == 0)
        return card;
    uint8_t *field = calloc(CARD_W * CARD_H, 4);
    if (!field)
        return NULL;
    snprintf(drawn_text, sizeof(drawn_text), "%s", rule_text);
    char text[MAX_TEXT];
    snprintf(text, sizeof(text), "%s", rule_text);
    char *bar = strchr(text, '|');
    const char *subtitle = "";
    if (bar) {
        *bar = 0;
        subtitle = bar + 1;
    }
    TitleDrawCard(field, text, subtitle);
    first_row = CARD_H;
    last_row = -1;
    for (int i = 0; i < CARD_W * CARD_H; i++) {
        const uint8_t *p = &field[i * 4];
        card[i] = NO_CARD;
        if (p[3]) {
            card[i] = (uint16)(p[2] >> 3 | (p[1] >> 3) << 5 | (p[0] >> 3) << 10);
            first_row = i / CARD_W < first_row ? i / CARD_W : first_row;
            last_row = i / CARD_W;
        }
    }
    free(field);
    *top = first_row;
    *bottom = last_row;
    return card;
}

/* The card as its tiles will have it: what was there before around the rectangle's edges, and
 * see-through where the Japanese was, with the card over that. Its colours are numbered, so that as it fades
 * in, only they have to be matched to the palette again. One rule has it at a time. */
enum { CARD_COLOURS = 256, CARD_HASH = 4096 };
static struct {
    const Drawn *of;
    int colours;
    uint16 colour[CARD_COLOURS];       /* 0 is see-through */
    uint8 value[8][CARD_COLOURS];      /* as last matched, in each palette */
    uint8 pixels[MAX_CELLS * TILE_PIXELS * TILE_PIXELS];
} g_card;

static bool ComposeCard(const Rule *rule, const Drawn *drawn) {
    static struct {
        uint16 colour;
        uint8 number;
        bool used;
    } numbers[CARD_HASH];
    int top, bottom;
    const uint16 *card = LogoCard(rule->text, &top, &bottom);
    g_card.of = NULL;
    if (!card || drawn->ow * drawn->oh > (int)sizeof(g_card.pixels))
        return false;
    memset(numbers, 0, sizeof(numbers));
    g_card.colours = 1;
    g_card.colour[0] = SEE_THROUGH;
    /* Centred on the rectangle, and cut off at its edges. */
    const int dx = rule->x + rule->w / 2 - CARD_W / 2;
    const int dy = rule->y + (rule->h - (bottom - top + 1)) / 2 - top;
    for (int j = 0; j < drawn->oh; j++) {
        for (int i = 0; i < drawn->ow; i++) {
            const int x = drawn->ox + i, y = drawn->oy + j, cx = x - dx, cy = y - dy;
            uint16 colour = drawn->before[j * drawn->ow + i];
            if (x >= rule->x && y >= rule->y && x < rule->x + rule->w && y < rule->y + rule->h) {
                colour = SEE_THROUGH;
                if (cx >= 0 && cx < CARD_W && cy >= top && cy <= bottom && card[cy * CARD_W + cx] != NO_CARD)
                    colour = card[cy * CARD_W + cx];
            }
            int number = 0;
            if (colour != SEE_THROUGH) {
                uint32 at = (colour * 2654435761u) >> 20;
                while (numbers[at].used && numbers[at].colour != colour)
                    at = (at + 1) % CARD_HASH;
                if (!numbers[at].used) {
                    int same = 1;
                    if (g_card.colours < CARD_COLOURS) {
                        same = g_card.colours++;
                        g_card.colour[same] = colour;
                    } else {  /* too many: the nearest of those there are */
                        for (int n = 2; n < CARD_COLOURS; n++)
                            same = Distance(g_card.colour[n], colour) < Distance(g_card.colour[same], colour) ? n : same;
                    }
                    numbers[at].used = true;
                    numbers[at].colour = colour;
                    numbers[at].number = (uint8)same;
                }
                number = numbers[at].number;
            }
            g_card.pixels[j * drawn->ow + i] = (uint8)number;
        }
    }
    g_card.of = drawn;
    return true;
}

/* Matches the card's colours to the palettes and draws the tiles where that changed, or all of
 * them. Whether it drew any. */
static bool PaintCard(const Rule *rule, Drawn *drawn, bool all) {
    const int planes = LayerBpp(rule->layer), across = drawn->ow / TILE_PIXELS;
    bool matched[8] = {false}, changed[8] = {false}, any = false;
    for (int c = 0; c < drawn->cells; c++) {
        const int palette = planes == 8 ? 0 : g_ppu->vram[drawn->entry_at[c]] >> 10 & 7;
        uint8 *value = g_card.value[palette];
        if (!matched[palette]) {
            matched[palette] = true;
            changed[palette] = all;
            for (int n = 1; n < g_card.colours; n++) {
                uint8 now = (uint8)NearestValue(planes, palette << planes & 255, g_card.colour[n]);
                changed[palette] |= now != value[n];
                value[n] = now;
            }
        }
        if (!changed[palette])
            continue;
        any = true;
        const uint8 *from = g_card.pixels + (c / across * drawn->ow + c % across) * TILE_PIXELS;
        const uint32 base = TileBase(rule->layer, drawn->tile[c]);
        for (int y = 0; y < TILE_PIXELS; y++, from += drawn->ow) {
            uint32 words[4] = {0};
            for (int x = 0; x < TILE_PIXELS; x++) {
                uint32 v = value[from[x]];
                for (int pair = 0; pair < planes / 2; pair++, v >>= 2)
                    words[pair] = words[pair] << 1 | (v & 1) | (v & 2) << 7;
            }
            for (int pair = 0; pair < planes / 2; pair++) {
                const int at = y + pair * WORDS_PER_PLANE_PAIR;
                g_ppu->vram[(base + (uint32)at) & 0x7FFF] = drawn->words[c][at] = (uint16)words[pair];
            }
        }
    }
    return any;
}

/* A step of the card's fade: its tiles are still its own, and only the palettes have changed.
 * False if it needs drawing from the start. */
static bool RepaintCard(const Rule *rule, Drawn *drawn) {
    if (g_card.of != drawn)
        return false;
    const int best = BestPalette(rule, drawn), middle = SpotAt(rule->layer, rule->x + rule->w / 2, rule->y + rule->h / 2).palette;
    if (LayerBpp(rule->layer) < 8 && best != middle)
        return false;
    memset(g_nearest, 0, sizeof(g_nearest));
    if (PaintCard(rule, drawn, false))
        ForgetLooks();
    return true;
}

/* The rule's cells on screen, whole tiles of its layer. */
static void SetCellArea(const Rule *rule, Drawn *drawn) {
    const int hs = g_ppu->hScroll[rule->layer], vs = g_ppu->vScroll[rule->layer];
    drawn->ox = ((rule->x + hs) & ~7) - hs;
    drawn->oy = ((rule->y + vs) & ~7) - vs;
    drawn->ow = ((rule->x + rule->w - 1 + hs) | 7) - hs + 1 - drawn->ox;
    drawn->oh = ((rule->y + rule->h - 1 + vs) | 7) - vs + 1 - drawn->oy;
}

/* first: the picture as the game drew it, which is kept to draw again from if needed. */
static void DrawRule(const Rule *rule, Drawn *drawn, bool first) {
    const int layer = rule->layer;
    memset(g_nearest, 0, sizeof(g_nearest));
    ForgetLooks();
    if (first) {
        if (rule->logo) {
            drawn->paper = LOGO_PAPER;
            drawn->ink = LOGO_INK;
        } else {
            SignColours(rule, &drawn->paper, &drawn->ink);
        }
        if (getenv("PVS_TRACE_ART"))
            fprintf(stderr, "[art] draw '%s' paper %04x ink %04x\n", rule->text, drawn->paper, drawn->ink);
        if (drawn->paper == drawn->ink || !drawn->paper && !drawn->ink)
            return;
        SetCellArea(rule, drawn);
        if (g_card.of == drawn)
            g_card.of = NULL;
        free(drawn->before);
        drawn->before = malloc((size_t)(drawn->ow * drawn->oh) * sizeof(uint16));
        if (!drawn->before)
            return;
        for (int j = 0; j < drawn->oh; j++)
            ReadRow(layer, drawn->ox, drawn->oy + j, drawn->ow, drawn->before + j * drawn->ow);
    }
    /* A rule in the layer's own space may have moved on screen since the first time. */
    SetCellArea(rule, drawn);
    if (!MakeTilesPrivate(rule, drawn)) {
        fprintf(stderr, "[art] no free tiles for: %s\n", rule->text);
        drawn->active = false;
        return;
    }
    if (rule->logo && (g_card.of == drawn || ComposeCard(rule, drawn))) {
        PaintCard(rule, drawn, true);
        drawn->active = true;
        return;
    }
    for (int j = 0; j < drawn->oh; j++)
        WriteRow(layer, drawn->ox, drawn->oy + j, drawn->ow, drawn->before + j * drawn->ow);
    if (rule->logo) {  /* no memory for the card */
        Remember(rule, drawn);
        return;
    }
    int paper = drawn->paper, ink = drawn->ink;
    if (rule->fill) {
        for (int j = 0; j < rule->h; j++) {
            for (int i = 0; i < rule->w; i++)
                PutColour(rule->layer, rule->x + i, rule->y + j, paper);
        }
    }
    /* Rows are split by "|", and centred both ways. */
    char text[MAX_TEXT];
    snprintf(text, sizeof(text), "%s", rule->text);
    const char *rows[8];
    int row_count = 0;
    for (char *part = strtok(text, "|"); part && row_count < 8; part = strtok(NULL, "|"))
        rows[row_count++] = part;
    int scale = rule->big ? 2 : 1;
    int row_height = (rule->tiny ? TEXT_TINY_ROWS : GLYPH_ROWS) * scale + LINE_GAP;
    int top = rule->y + (rule->h - row_count * row_height + LINE_GAP) / 2;
    for (int r = 0; r < row_count; r++) {
        int width = 0;
        for (const char *p = rows[r]; *p; p++)
            width += Advance(rule, *p) * scale;
        int pen = rule->x + (rule->w - width) / 2;
        for (const char *p = rows[r]; *p; p++) {
            const Glyph *glyph = rule->tiny ? NULL : FontGlyph((uint8)*p);
            int columns = rule->tiny ? TEXT_TINY_COLUMNS : glyph ? glyph->width : 0;
            int lines = rule->tiny ? TEXT_TINY_ROWS : GLYPH_ROWS;
            for (int j = 0; j < lines; j++) {
                for (int i = 0; i < columns; i++) {
                    bool on = rule->tiny ? TextTinyPixel(*p, i, j) : (glyph->rows[j] & (0x8000 >> i)) != 0;
                    for (int sy = 0; on && sy < scale; sy++) {
                        for (int sx = 0; sx < scale; sx++)
                            PutColour(rule->layer, pen + i * scale + sx, top + r * row_height + j * scale + sy, ink);
                    }
                }
            }
            pen += Advance(rule, *p) * scale;
        }
    }
    Remember(rule, drawn);
}

void ArtLoad(const char *language, int part) {
    static const char *const kParts[] = {"zen", "chu", "kou"};
    g_rule_count = 0;
    memset(g_steady, 0, sizeof(g_steady));
    memset(g_banned, 0, sizeof(g_banned));
    ForgetLooks();
    g_card.of = NULL;
    for (int i = 0; i < MAX_RULES; i++)
        g_drawn[i].active = false;
    char leaf[128], path[1024];
    snprintf(leaf, sizeof(leaf), "translation/%s/art.txt", language);
    AssetPath(leaf, path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char line[256];
    while (fgets(line, sizeof(line), f) && g_rule_count < MAX_RULES) {
        line[strcspn(line, "\r\n")] = 0;
        char parts[32], style[16];
        Rule rule = {0};
        int used = 0;
        if (sscanf(line, "art %31s %d %d %d %d %d %x %15s %n", parts, &rule.layer, &rule.x, &rule.y, &rule.w, &rule.h,
                   &rule.hash, style, &used) < 8 || !used)
            continue;
        if (!strstr(parts, kParts[part]))
            continue;
        rule.tiny = strstr(style, "tiny") != NULL;
        rule.big = strstr(style, "big") != NULL;
        rule.map = strstr(style, "map") != NULL;
        rule.fill = strstr(style, "over") == NULL;
        rule.logo = strstr(style, "logo") != NULL;
        snprintf(rule.text, sizeof(rule.text), "%s", line + used);
        g_rules[g_rule_count++] = rule;
        int top, bottom;
        if (rule.logo)
            LogoCard(rule.text, &top, &bottom);  /* now, rather than in the middle of the game */
    }
    fclose(f);
}

/* Development aid: PVS_TRACE_ART=<file> of "<name> <layer> <x> <y> <w> <h>" lines prints each
 * rectangle's hash when it changes, with the clock, for writing a rule. */
static void TraceArt(void) {
    enum { MAX_TRACE = 64 };
    static struct {
        char name[24];
        int layer, x, y, w, h;
        uint32 last;
    } rects[MAX_TRACE];
    static int count = -1;
    if (count < 0) {
        count = 0;
        const char *path = getenv("PVS_TRACE_ART");
        FILE *f = path ? fopen(path, "r") : NULL;
        while (f && count < MAX_TRACE && fscanf(f, "%23s %d %d %d %d %d", rects[count].name, &rects[count].layer, &rects[count].x,
                                                &rects[count].y, &rects[count].w, &rects[count].h) == 6)
            count++;
        if (f)
            fclose(f);
    }
    const char *thumbs = getenv("PVS_TRACE_ART_DIR");
    const bool map = getenv("PVS_TRACE_ART_MAP") != NULL;
    for (int i = 0; i < count; i++) {
        if (!LayerBpp(rects[i].layer))
            continue;
        int sx = rects[i].x - (map ? g_ppu->hScroll[rects[i].layer] & 511 : 0);
        int sy = rects[i].y - (map ? g_ppu->vScroll[rects[i].layer] & 511 : 0);
        uint32 hash = HashRect(rects[i].layer, sx, sy, rects[i].w, rects[i].h);
        if (hash != rects[i].last && thumbs) {
            char name[256];
            snprintf(name, sizeof(name), "%s/%s_%d_%08x.ppm", thumbs, rects[i].name, rects[i].layer, hash);
            FILE *t = fopen(name, "wb");
            if (t) {
                fprintf(t, "P6 %d %d 255\n", rects[i].w, rects[i].h);
                for (int y = 0; y < rects[i].h; y++) {
                    for (int x = 0; x < rects[i].w; x++) {
                        TileSpot spot = SpotAt(rects[i].layer, sx + x, sy + y);
                        int base = spot.planes == 8 ? 0 : spot.palette << spot.planes;
                        int c = g_ppu->cgram[(base + GetPixel(rects[i].layer, sx + x, sy + y)) & 255];
                        uint8 rgb[3] = {(uint8)((c & 31) * 8), (uint8)((c >> 5 & 31) * 8), (uint8)((c >> 10 & 31) * 8)};
                        fwrite(rgb, 1, 3, t);
                    }
                }
                fclose(t);
            }
        }
        if (hash != rects[i].last)
            fprintf(stderr, "[art] %s layer %d hash %08x mode %d scroll %d,%d clock %d:%d.%d\n", rects[i].name,
                    rects[i].layer, hash, g_ppu->bgmode, g_ppu->hScroll[rects[i].layer] & 511, g_ppu->vScroll[rects[i].layer] & 511, g_cpu.ram[0x4183], g_cpu.ram[0x4184], g_cpu.ram[0x4185]);
        rects[i].last = hash;
    }
}

/* Whether the palettes a rule's tiles use held still since the last frame: pictures fade in
 * by changing them. Only those: elsewhere on screen colours may cycle all the time. */
static bool PaletteSteady(const Rule *rule, uint32 *last, Look *look) {
    const int layer = rule->layer, bpp = LayerBpp(layer);
    uint32 used = look->palettes;
    for (int j = 0; j < rule->h && !look->palettes; j += 8) {
        for (int i = 0; i < rule->w; i += 8)
            used |= 1u << SpotAt(layer, rule->x + i, rule->y + j).palette;
    }
    look->palettes = used;
    uint32 hash = 2166136261u;
    for (int palette = 0; palette < 8; palette++) {
        if (bpp == 8 ? palette == 0 : (used >> palette & 1)) {
            int base = bpp == 8 ? 0 : palette << bpp, count = 1 << bpp;
            for (int c = 0; c < count; c++)
                hash = (hash ^ g_ppu->cgram[(base + c) & 255]) * 16777619u;
        }
    }
    bool steady = hash == *last;
    *last = hash;
    return steady;
}

void ArtPictureHeld(void) { g_held = true; }

void ArtOnFrame(void) {
    if (!g_ppu)
        return;
    TraceArt();
    if (!g_held)
        ForgetLooks();
    g_held = false;
    for (int i = 0; i < g_rule_count; i++) {
        Rule screen = g_rules[i];
        if (screen.map) {
            screen.x -= g_ppu->hScroll[screen.layer] & 511;
            screen.y -= g_ppu->vScroll[screen.layer] & 511;
            if (screen.x < 0 || screen.y < 0 || screen.x + screen.w > 256 || screen.y + screen.h > 224)
                continue;
        }
        const Rule *rule = &screen;
        if (!LayerBpp(rule->layer))
            continue;
        Drawn *drawn = &g_drawn[i];
        Look *look = &g_looks[i];
        const bool steady = PaletteSteady(rule, &g_palettes[i], look);
        if (drawn->active) {
            /* Still this picture? Then check the tiles it was given are as it left them. */
            bool ours = true, intact = true;
            for (int c = 0; c < drawn->cells && ours && !look->sound; c++) {
                ours = (g_ppu->vram[drawn->entry_at[c]] & 0x3FF) == drawn->tile[c];
                for (int w = 0; ours && w < LayerBpp(rule->layer) * 4; w++) {
                    if (g_ppu->vram[(TileBase(rule->layer, drawn->tile[c]) + (uint32)w) & 0x7FFF] != drawn->words[c][w]) {
                        g_banned[drawn->tile[c]] = true;
                        intact = false;
                    }
                }
            }
            look->sound = ours && intact;
            if (!ours) {
                drawn->active = false;
            } else if (steady && (!intact || rule->logo && drawn->palettes != g_palettes[i])) {
                /* A logo's colours are picked from its palette, which may still be fading in. */
                if (!intact || !RepaintCard(rule, drawn))
                    DrawRule(rule, drawn, false);
                drawn->palettes = g_palettes[i];
            }
            continue;
        }
        if (steady && !look->hashed) {
            look->hash = HashRect(rule->layer, rule->x, rule->y, rule->w, rule->h);
            look->hashed = true;
        }
        if (steady && look->hash == rule->hash) {
            if (++g_steady[i] == STEADY_FRAMES) {
                DrawRule(rule, drawn, true);
                drawn->palettes = g_palettes[i];
            }
        } else {
            g_steady[i] = 0;
        }
    }
}
