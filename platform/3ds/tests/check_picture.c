#include "check_picture.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "picture.h"
#include "reference.h"

/* The GPU's colours are 8 bits before they're added and dimmed, the console's 5. */
enum { GPU_TOLERANCE = 4, MAX_SAVED = 24 };

static PictureTotals g_totals;

const PictureTotals *PictureCheckTotals(void) { return &g_totals; }

void SavePicture(const char *path, const uint32 *const *pictures, int count) {
    FILE *f = fopen(path, "wb");
    if (!f)
        return;
    fprintf(f, "P6\n%d %d\n255\n", PIC_WIDTH * count, PIC_HEIGHT);
    for (int y = 0; y < PIC_HEIGHT; y++) {
        for (int i = 0; i < count; i++) {
            for (int x = 0; x < PIC_WIDTH; x++) {
                uint32 c = pictures[i][y * PIC_WIDTH + x];
                fputc((int)(c >> 24), f);
                fputc((int)(c >> 16 & 0xFF), f);
                fputc((int)(c >> 8 & 0xFF), f);
            }
        }
    }
    fclose(f);
}

static void Reference(uint32 *pixels) {
    int count;
    const RtBand *bands = RtBands(&count);
    ReferenceMemory(g_ppu->vram, g_ppu->cgram, g_ppu->oam);
    for (int b = 0; b < count; b++) {
        const PpuRegs *r = &bands[b].regs;
        ReferenceWrite(0x00, r->inidisp);
        ReferenceWrite(0x01, r->obsel);
        ReferenceWrite(0x05, r->bgmode);
        ReferenceWrite(0x06, r->mosaic);
        for (int i = 0; i < 4; i++) {
            ReferenceWrite((uint8)(0x07 + i), r->bgXsc[i]);
            /* Twice over, as the low bits come from the write before. */
            for (int again = 0; again < 2; again++) {
                ReferenceWrite((uint8)(0x0D + i * 2), (uint8)r->hScroll[i]);
                ReferenceWrite((uint8)(0x0D + i * 2), (uint8)(r->hScroll[i] >> 8));
                ReferenceWrite((uint8)(0x0E + i * 2), (uint8)r->vScroll[i]);
                ReferenceWrite((uint8)(0x0E + i * 2), (uint8)(r->vScroll[i] >> 8));
            }
        }
        ReferenceWrite(0x0B, (uint8)r->bgTileAdr);
        ReferenceWrite(0x0C, (uint8)(r->bgTileAdr >> 8));
        for (int i = 0; i < 3; i++)
            ReferenceWrite((uint8)(0x23 + i), (uint8)(r->windowsel >> i * 8));
        ReferenceWrite(0x26, r->window1left);
        ReferenceWrite(0x27, r->window1right);
        ReferenceWrite(0x28, r->window2left);
        ReferenceWrite(0x29, r->window2right);
        ReferenceWrite(0x2A, (uint8)r->wbgobjlog);
        ReferenceWrite(0x2B, (uint8)(r->wbgobjlog >> 8));
        for (int i = 0; i < 2; i++) {
            ReferenceWrite((uint8)(0x2C + i), r->screenEnabled[i]);
            ReferenceWrite((uint8)(0x2E + i), r->screenWindowed[i]);
        }
        ReferenceWrite(0x30, r->cgwsel);
        ReferenceWrite(0x31, r->cgadsub);
        for (int c = 0; c < 3; c++)
            ReferenceWrite(0x32, (uint8)(0x20 << c | (r->fixedColor >> c * 5 & 31)));
        ReferenceWrite(0x33, r->setini);
        ReferenceRows(bands[b].row, b + 1 < count ? bands[b + 1].row : PIC_HEIGHT, pixels);
    }
}

static uint16 Texel(const uint16 *texture, int u, int v) {
    u &= PIC_TEXTURE_SIZE - 1;
    v &= PIC_TEXTURE_SIZE - 1;
    int morton = 0;
    for (int bit = 0; bit < 3; bit++)
        morton |= (u >> bit & 1) << bit * 2 | (v >> bit & 1) << (bit * 2 + 1);
    return texture[((v >> 3) * 32 + (u >> 3)) * 64 + morton];
}

/* What picture.h says a GPU does with the rectangles. */
static void Rasterise(const Picture *pic, uint32 *pixels) {
    static int depth[PIC_WIDTH * PIC_HEIGHT];
    static uint8 sprite[PIC_WIDTH * PIC_HEIGHT];
    for (int i = 0; i < PIC_WIDTH * PIC_HEIGHT; i++) {
        depth[i] = -1;
        sprite[i] = 0;
        pixels[i] = 0xFF;
    }
    for (int d = 0; d < pic->draw_count; d++) {
        const PicDraw *draw = &pic->draws[d];
        for (int i = draw->first; i < draw->first + draw->count; i++) {
            const PicVertex *a = &pic->vertices[i * 4], *right = a + 1, *below = a + 2;
            for (int y = a->y; y < below->y; y++) {
                for (int x = a->x; x < right->x; x++) {
                    int at = y * PIC_WIDTH + x;
                    /* Backwards texels are sampled at their middles too. */
                    int u = a->u0 + (right->u0 > a->u0 ? x - a->x : -(x - a->x) - 1);
                    int v = a->v0 + (below->v0 > a->v0 ? y - a->y : -(y - a->y) - 1);
                    uint16 texel = draw->flags & PIC_BACKDROP ? 1 : Texel(pic->textures[draw->texture], u, v);
                    if (!(texel & 1) || a->z <= depth[at] || ((draw->flags & PIC_SPRITES) && sprite[at]))
                        continue;
                    uint16 other = draw->flags & PIC_ADD_BG3
                                       ? Texel(pic->textures[PIC_TEX_BG3_BOTH], a->u1 + x - a->x, a->v1 + y - a->y) : 0;
                    const uint8 tint[3] = {a->r, a->g, a->b};
                    uint32 rgba = 0xFF;
                    for (int c = 0; c < 3; c++) {
                        int five = texel >> (11 - c * 5) & 31, add = other >> (11 - c * 5) & 31;
                        int value = draw->flags & PIC_BACKDROP ? pic->backdrop[c] : five << 3 | five >> 2;
                        value += other & 1 ? add << 3 | add >> 2 : tint[c];
                        rgba |= (uint32)((value > 255 ? 255 : value) * a->a / 255) << (24 - c * 8);
                    }
                    depth[at] = a->z;
                    sprite[at] |= (uint8)((draw->flags & PIC_SPRITES) != 0);
                    pixels[at] = rgba;
                }
            }
        }
    }
}

static int Difference(const uint32 *a, const uint32 *b) {
    int worst = 0;
    for (int i = 0; i < PIC_WIDTH * PIC_HEIGHT; i++) {
        if (a[i] == b[i])
            continue;
        for (int c = 8; c < 32; c += 8) {
            int d = abs((int)(a[i] >> c & 0xFF) - (int)(b[i] >> c & 0xFF));
            worst = d > worst ? d : worst;
        }
    }
    return worst;
}

static bool SameAsLast(void) {
    static struct {
        uint16 vram[0x8000], cgram[0x100];
        uint8 oam[0x220];
        RtBand bands[RT_MAX_BANDS];
        int count;
    } last;
    int count;
    const RtBand *bands = RtBands(&count);
    const size_t size = sizeof(RtBand) * (size_t)count;
    bool same = count == last.count && memcmp(bands, last.bands, size) == 0 &&
                memcmp(g_ppu->oam, last.oam, sizeof(last.oam)) == 0 &&
                memcmp(g_ppu->cgram, last.cgram, sizeof(last.cgram)) == 0 &&
                memcmp(g_ppu->vram, last.vram, sizeof(last.vram)) == 0;
    if (!same) {
        last.count = count;
        memcpy(last.bands, bands, size);
        memcpy(last.oam, g_ppu->oam, sizeof(last.oam));
        memcpy(last.cgram, g_ppu->cgram, sizeof(last.cgram));
        memcpy(last.vram, g_ppu->vram, sizeof(last.vram));
    }
    return same;
}

void CheckPicture(const char *dir, int frame) {
    static uint32 reference[PIC_WIDTH * PIC_HEIGHT], drawn[PIC_WIDTH * PIC_HEIGHT], built[PIC_WIDTH * PIC_HEIGHT];
    static Picture pic;
    static int saved;
    PictureTotals *t = &g_totals;
    t->frames++;
    if (SameAsLast())
        return;
    t->distinct++;
    if (!pic.vertices) {
        pic.vertices = (PicVertex *)calloc(PIC_MAX_RECTS * 4, sizeof(PicVertex));
        for (int i = 0; i < PIC_TEX_COUNT; i++)
            pic.textures[i] = (uint16 *)calloc(1, PIC_TEXTURE_BYTES);
    }
    Reference(reference);
    PictureDraw(drawn);
    int draw_off = Difference(reference, drawn), build_off = 0;
    if (PictureBuild(&pic)) {
        Rasterise(&pic, built);
        build_off = Difference(reference, built);
        t->max_rects = pic.rects > t->max_rects ? pic.rects : t->max_rects;
        t->max_draws = pic.draw_count > t->max_draws ? pic.draw_count : t->max_draws;
        t->max_tiles = pic.tiles_written > t->max_tiles ? pic.tiles_written : t->max_tiles;
        t->tiles += pic.tiles_written;
    } else {
        t->sent_to_cpu++;
        memcpy(built, drawn, sizeof(built));
    }
    t->draw_wrong += draw_off != 0;
    t->build_wrong += build_off > GPU_TOLERANCE;
    t->worst_difference = build_off > t->worst_difference ? build_off : t->worst_difference;
    if ((draw_off || build_off > GPU_TOLERANCE) && saved < MAX_SAVED) {
        char path[300];
        int clock = RtClockFrames();
        snprintf(path, sizeof(path), "%s/wrong_%02d_%06d.ppm", dir, saved++, frame);
        SavePicture(path, (const uint32 *const[]){reference, drawn, built}, 3);
        printf("frame %d, clock %02d:%02d.%02d: CPU off by %d, GPU by %d: %s\n", frame, clock / 3600, clock / 60 % 60,
               clock % 60, draw_off, build_off, path);
    }
}
