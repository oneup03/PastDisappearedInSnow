#pragma once
#include "canvas.h"
#include "types.h"

/* Both screens, with the GPU: the runtime's picture on one of them, and a canvas over each. */

typedef enum VideoScreen { VIDEO_TOP, VIDEO_BOTTOM, VIDEO_NEITHER } VideoScreen;
/* Every pixel as it is; the right shape, as tall as the screen; or as wide as it too. */
typedef enum VideoSize { VIDEO_EXACT, VIDEO_FIT, VIDEO_STRETCH } VideoSize;

typedef struct VideoRect {
    int left, top, width, height;
} VideoRect;

bool VideoInit(void);
void VideoExit(void);

/* To draw on, as big as the screen: what's on it goes over the picture. Say when it has changed. */
Canvas *VideoCanvas(VideoScreen screen);
void VideoCanvasChanged(VideoScreen screen);

/* How far in from each side of a screen the picture shows through what's on its canvas, if at all, and
 * how solid that is, out of 255. */
void VideoSeeThrough(VideoScreen screen, int width, int solid);

/* Draws the last frame the runtime ran on `picture`, and the canvases. new_picture: it has run one
 * since the last time. Waits for the GPU to finish the one before. */
void VideoShow(VideoScreen picture, VideoSize size, bool new_picture);

/* Whether the GPU finishes what it's been given, within a couple of seconds. VideoShow would wait for ever. */
bool VideoAnswers(void);

/* Where that puts the picture. */
VideoRect VideoPictureRect(VideoScreen screen, VideoSize size);

/* The picture in video memory, as 0xRRGGBBAA rows of 256, for the checks. */
void VideoReadPicture(uint32 *pixels);
/* Whether the last picture was drawn by PictureDraw. */
bool VideoPictureOnCpu(void);
