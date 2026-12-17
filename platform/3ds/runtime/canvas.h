#pragma once
#include "types.h"
#include "ui_strings.h"

/* Something to draw the 3DS version's own screens on. Pixels are RGBA 5551, red highest; 0 is
 * see-through, for what's over the game's picture. */
typedef struct Canvas {
    uint16 *pixels;
    int width, height, stride;
    UiLanguage language;  /* of the text */
} Canvas;

/* From 8 bits each. */
#define CANVAS_RGB(r, g, b) ((uint16)(((r) >> 3) << 11 | ((g) >> 3) << 6 | ((b) >> 3) << 1 | 1))
enum { CANVAS_TEXT_HEIGHT = 12 };

void CanvasFill(Canvas *c, int x, int y, int width, int height, uint16 colour);
/* A filled box with a one-pixel edge. */
void CanvasBox(Canvas *c, int x, int y, int width, int height, uint16 fill, uint16 edge);

/* Text from UiText or in plain ASCII. Returns where it ends. */
int CanvasText(Canvas *c, int x, int y, const char *text, uint16 colour);
int CanvasTextWidth(const Canvas *c, const char *text);
void CanvasTextCentred(Canvas *c, int x, int width, int y, const char *text, uint16 colour);

/* A language's name in itself, whatever language the canvas is in, ending at x. */
void CanvasLanguageName(Canvas *c, int right, int y, UiLanguage language, uint16 colour);

/* A 256x224 picture as src/title.c draws them: B, G, R, A. */
void CanvasPicture(Canvas *c, int x, int y, const uint8 *bgra);
