#pragma once
#include "types.h"

/* Puts the runtime's picture on a screen with the GPU. */

typedef enum VideoScreen { VIDEO_TOP, VIDEO_BOTTOM } VideoScreen;
/* Every pixel as it is; the right shape, as tall as the screen; or as wide as it too. */
typedef enum VideoSize { VIDEO_EXACT, VIDEO_FIT, VIDEO_STRETCH, VIDEO_SIZES } VideoSize;

bool VideoInit(void);
void VideoExit(void);

/* Draws the last frame the runtime ran. Waits for the GPU to finish the one before. */
void VideoShow(VideoScreen screen, VideoSize size);

/* For the status line: the last frame's times, in ms. */
typedef struct VideoTimes {
    float build;  /* the CPU's share */
    float gpu;    /* the GPU's, for the frame before */
    bool on_cpu;  /* drawn by PictureDraw */
} VideoTimes;
VideoTimes VideoLastTimes(void);

/* The picture in video memory, as 0xRRGGBBAA rows of 256, for the checks. */
void VideoReadPicture(uint32 *pixels);
