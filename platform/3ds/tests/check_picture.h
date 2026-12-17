#pragma once
#include "types.h"

/* Compares the last frame drawn three ways: snesrecomp's renderer, PictureDraw, and PictureBuild's
 * rectangles run the way the 3DS's GPU would. Frames that are the last one again are skipped. */
typedef struct PictureTotals {
    int frames, distinct, sent_to_cpu;
    int draw_wrong, build_wrong, worst_difference;
    int max_rects, max_draws, max_tiles;
    long tiles;
} PictureTotals;

/* A wrong frame is saved to dir as three pictures side by side, the first few times. */
void CheckPicture(const char *dir, int frame);
const PictureTotals *PictureCheckTotals(void);
/* The rectangles' picture, whatever it is. */
void SavePicture(const char *path, const uint32 *const *pictures, int count);
