#pragma once
#include "rt.h"
#include "types.h"

/* The last frame's picture, two ways. Both are portable, so both are checked on a PC.
 *
 * PictureBuild makes work for a GPU: textures, and rectangles to draw with them. It does only what
 * this game does, and says no to the rest.
 * PictureDraw draws it on the CPU, row by row. It takes everything in modes 0 and 1. */

enum { PIC_WIDTH = 256, PIC_HEIGHT = 224, PIC_TEXTURE_SIZE = 256 };

/* 0xRRGGBBAA, PIC_WIDTH a row. */
void PictureDraw(uint32 *pixels);

/* ---- for a GPU ------------------------------------------------------------------ */

/* Each texture is 256x256, of 16-bit RGBA 5551 (red highest, alpha lowest), as the 3DS keeps them:
 * 8x8 tiles from the top left, each in Morton order. A layer has one for each priority its tiles
 * can have. BG3 has another with both, for when it's on the subscreen. While a layer has the mosaic
 * effect, what shows of it is made up in one of four more, as it is on the screen. */
enum {
    PIC_TEX_BG1_LOW, PIC_TEX_BG1_HIGH,
    PIC_TEX_BG2_LOW, PIC_TEX_BG2_HIGH,
    PIC_TEX_BG3_LOW, PIC_TEX_BG3_HIGH,
    PIC_TEX_BG3_BOTH,
    PIC_TEX_SPRITES,
    PIC_TEX_MOSAIC, PIC_TEX_MOSAIC_END = PIC_TEX_MOSAIC + 4,
    PIC_TEX_COUNT = PIC_TEX_MOSAIC_END,
    PIC_TEXTURE_BYTES = PIC_TEXTURE_SIZE * PIC_TEXTURE_SIZE * 2,
};

/* A corner. Four make a rectangle: top left, top right, bottom left, bottom right. x and y are
 * the picture's, z the depth: the highest in front. u and v are texels from the top left, and may
 * run past the edges, where the texture repeats: u0, v0 in the draw's own texture, u1, v1 in
 * PIC_TEX_BG3_BOTH. r, g, b is the fixed colour to add to this layer, and a is the brightness. */
typedef struct PicVertex {
    int16 x, y, z, unused;
    int16 u0, v0, u1, v1;
    uint8 r, g, b, a;
} PicVertex;

/* A run of rectangles with the same state. A pixel is:
 *   base = the texture's, or the backdrop for PIC_BACKDROP; nothing is drawn where its alpha is 0
 *   add  = the vertex's colour, or for PIC_ADD_BG3, PIC_TEX_BG3_BOTH's where its alpha isn't 0
 *   out  = min(base + add, 1) * brightness
 * It's drawn where z is higher than what's there. PIC_SPRITES are drawn only where no sprite has
 * been, whatever their z, as the console puts the first sprite in the list in front. They come first. */
enum { PIC_BACKDROP = 1, PIC_ADD_BG3 = 2, PIC_SPRITES = 4 };
typedef struct PicDraw {
    uint8 texture, flags;
    uint16 first, count;  /* rectangles */
} PicDraw;

enum { PIC_MAX_RECTS = 6000, PIC_MAX_DRAWS = 32 };
typedef struct Picture {
    uint16 *textures[PIC_TEX_COUNT];  /* given by the caller, zeroed */
    PicVertex *vertices;              /* given by the caller: room for PIC_MAX_RECTS * 4 */
    int rects;
    PicDraw draws[PIC_MAX_DRAWS];
    int draw_count;
    uint8 backdrop[3];
    /* What PictureBuild has written to each texture, in bytes: to flush. Empty if from >= to. */
    struct {
        uint32 from, to;
    } written[PIC_TEX_COUNT];
    int tiles_written;
} Picture;

/* False if the frame needs PictureDraw. The textures must not be in use while it runs, and what's
 * in them is kept for the next frame. */
bool PictureBuild(Picture *pic);
