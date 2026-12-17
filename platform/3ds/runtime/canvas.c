#include "canvas.h"

#include "font.h"

void CanvasFill(Canvas *c, int x, int y, int width, int height, uint16 colour) {
    for (int j = y < 0 ? 0 : y; j < y + height && j < c->height; j++) {
        for (int i = x < 0 ? 0 : x; i < x + width && i < c->width; i++)
            c->pixels[j * c->stride + i] = colour;
    }
}

void CanvasBox(Canvas *c, int x, int y, int width, int height, uint16 fill, uint16 edge) {
    CanvasFill(c, x, y, width, height, edge);
    CanvasFill(c, x + 1, y + 1, width - 2, height - 2, fill);
}

typedef struct Character {
    int width, advance;
    uint16 rows[GLYPH_ROWS];
} Character;

static void FromGlyph(const Glyph *glyph, Character *out) {
    if (!glyph)
        return;
    out->width = glyph->width;
    out->advance = FontAdvance(glyph);
    for (int y = 0; y < GLYPH_ROWS; y++)
        out->rows[y] = glyph->rows[y];
}

static void FromJis(const uint8 *bitmap, int width, Character *out) {
    out->width = out->advance = width;
    for (int y = 0; y < GLYPH_ROWS; y++)
        out->rows[y] = (uint16)(bitmap[y * 2] << 8 | bitmap[y * 2 + 1]);
}

/* The next character of a text, which it moves past. */
static Character Next(UiLanguage language, const uint8 **text) {
    const uint8 *p = *text;
    uint8 bitmap[GLYPH_ROWS * 2];
    Character out = {0};
    uint32 code = *p++;
    if (language == UI_JAPANESE && code >= 0x80) {
        if ((code < 0xA0 || code >= 0xE0) && *p) {
            if (FontJisFullWidth((uint16)(code << 8 | *p++), bitmap))
                FromJis(bitmap, 12, &out);
        } else if (FontJisHalfWidth((uint8)code, bitmap)) {
            FromJis(bitmap, 6, &out);
        }
    } else {
        int more = code >= 0xF0 ? 3 : code >= 0xE0 ? 2 : code >= 0xC0 ? 1 : 0;
        code &= more == 3 ? 7 : more == 2 ? 15 : more == 1 ? 31 : 0x7F;
        for (; more && (*p & 0xC0) == 0x80; more--)
            code = code << 6 | (*p++ & 0x3Fu);
        FromGlyph(FontGlyph(code), &out);
    }
    *text = p;
    return out;
}

static void Draw(Canvas *c, int x, int y, const Character *character, uint16 colour) {
    for (int j = 0; j < GLYPH_ROWS; j++) {
        for (int i = 0; i < character->width; i++) {
            if ((character->rows[j] & (0x8000 >> i)) && x + i >= 0 && x + i < c->width && y + j >= 0 && y + j < c->height)
                c->pixels[(y + j) * c->stride + x + i] = colour;
        }
    }
}

int CanvasText(Canvas *c, int x, int y, const char *text, uint16 colour) {
    for (const uint8 *p = (const uint8 *)text; *p;) {
        Character character = Next(c->language, &p);
        Draw(c, x, y, &character, colour);
        x += character.advance;
    }
    return x;
}

int CanvasTextWidth(const Canvas *c, const char *text) {
    int width = 0;
    for (const uint8 *p = (const uint8 *)text; *p;)
        width += Next(c->language, &p).advance;
    return width;
}

void CanvasTextCentred(Canvas *c, int x, int width, int y, const char *text, uint16 colour) {
    CanvasText(c, x + (width - CanvasTextWidth(c, text)) / 2, y, text, colour);
}

void CanvasLanguageName(Canvas *c, int right, int y, UiLanguage language, uint16 colour) {
    /* The Chinese font is only there in Chinese, so its name is here: from Fusion Pixel (OFL). */
    static const uint16 kChinese[4][GLYPH_ROWS] = {
        {0x0000, 0x4200, 0x7BE0, 0x9480, 0x5FC0, 0x0040, 0x5F40, 0x5140, 0x5F40, 0x5140, 0x5F40, 0x40C0},
        {0x0000, 0x2200, 0x2200, 0x5FE0, 0x4200, 0xC700, 0x4A80, 0x4A80, 0x5240, 0x6FA0, 0x4200, 0x4200},
        {0x0000, 0x0400, 0x0400, 0xFFE0, 0x8420, 0x8420, 0x8420, 0xFFE0, 0x0400, 0x0400, 0x0400, 0x0400},
        {0x0000, 0x0800, 0x0400, 0xFFE0, 0x2080, 0x2080, 0x1100, 0x1100, 0x0A00, 0x0400, 0x1B00, 0xE0E0},
    };
    if (language == UI_CHINESE) {
        for (int i = 0; i < 4; i++) {
            Character character = {.width = 12};
            for (int j = 0; j < GLYPH_ROWS; j++)
                character.rows[j] = kChinese[i][j];
            Draw(c, right - (4 - i) * 12, y, &character, colour);
        }
        return;
    }
    Canvas own = *c;
    own.language = language;
    const char *name = language == UI_JAPANESE ? "\x93\xfa\x96\x7b\x8c\xea" : "English";
    CanvasText(&own, right - CanvasTextWidth(&own, name), y, name, colour);
}

void CanvasPicture(Canvas *c, int x, int y, const uint8 *bgra) {
    for (int j = 0; j < 224; j++) {
        for (int i = 0; i < 256; i++, bgra += 4) {
            if (x + i >= 0 && x + i < c->width && y + j >= 0 && y + j < c->height)
                c->pixels[(y + j) * c->stride + x + i] = CANVAS_RGB(bgra[2], bgra[1], bgra[0]);
        }
    }
}
