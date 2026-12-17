#include "ui.h"

#include <stdio.h>
#include <string.h>

UiModel g_ui;

static const uint16 kBack = CANVAS_RGB(14, 18, 44), kPanel = CANVAS_RGB(28, 36, 80), kPicked = CANVAS_RGB(48, 64, 136),
                    kEdge = CANVAS_RGB(88, 104, 168), kPickedEdge = CANVAS_RGB(255, 230, 120),
                    kInk = CANVAS_RGB(240, 244, 255), kMuted = CANVAS_RGB(136, 148, 188), kGold = CANVAS_RGB(255, 230, 120),
                    kBlack = CANVAS_RGB(0, 0, 0);

static const char *Text(UiString string) { return UiText(g_ui.settings.language, string); }

/* ---- pages -------------------------------------------------------------------------- */

typedef enum Page {
    PAGE_TITLE, PAGE_GAME, PAGE_PARTS, PAGE_LOAD, PAGE_SAVE, PAGE_OPTIONS, PAGE_SURE
} Page;

typedef enum ItemKind {
    ITEM_ACTION,    /* does `action` with `number` */
    ITEM_PAGE,      /* goes to page `number` */
    ITEM_BACK,
    ITEM_SETTING,   /* `number` is one of these */
} ItemKind;
enum { SETTING_TIME, SETTING_LANGUAGE, SETTING_PICTURE, SETTING_SIZE };
enum { MAX_ITEMS = 6, MAX_DEPTH = 4 };

typedef struct Item {
    ItemKind kind;
    UiString label;
    int number;
    UiAction action;
    bool off;             /* there, but can't be picked */
    bool ask;             /* are they sure? */
    const UiPlace *place; /* shown beside it */
} Item;

static struct {
    Page page;
    int picked;
} g_trail[MAX_DEPTH];  /* the way here; the last is what's open */
static int g_depth;
static Item g_asked;       /* on PAGE_SURE: what they're being asked about */
static UiString g_news = UI_STRINGS;

static int PageItems(Page page, Item *items) {
    static const UiString kParts[UI_PARTS] = {UI_PART1, UI_PART2, UI_PART3};
    int count = 0;
#define ADD(...) (items[count++] = (Item){__VA_ARGS__})
    bool any_part = false, any_slot = false;
    for (int i = 0; i < UI_PARTS; i++)
        any_part |= g_ui.parts[i];
    for (int i = 0; i < UI_SLOTS; i++)
        any_slot |= g_ui.slots[i].there;
    switch (page) {
    case PAGE_TITLE:
        ADD(ITEM_ACTION, UI_CONTINUE, 0, UI_DO_CONTINUE, .off = !g_ui.resume.there, .place = &g_ui.resume);
        ADD(ITEM_PAGE, UI_START, PAGE_PARTS, .off = !any_part);
        ADD(ITEM_PAGE, UI_LOAD, PAGE_LOAD, .off = !any_slot);
        ADD(ITEM_PAGE, UI_OPTIONS, PAGE_OPTIONS);
        ADD(ITEM_ACTION, UI_QUIT, 0, UI_DO_QUIT);
        break;
    case PAGE_GAME:
        ADD(ITEM_ACTION, UI_CARRY_ON, 0, UI_DO_RETURN);
        ADD(ITEM_PAGE, UI_SAVE, PAGE_SAVE);
        ADD(ITEM_PAGE, UI_LOAD, PAGE_LOAD, .off = !any_slot);
        ADD(ITEM_PAGE, UI_OPTIONS, PAGE_OPTIONS);
        ADD(ITEM_ACTION, UI_LEAVE, 0, UI_DO_LEAVE);
        break;
    case PAGE_PARTS:
        for (int i = 0; i < UI_PARTS; i++)
            ADD(ITEM_ACTION, kParts[i], i, UI_DO_START, .off = !g_ui.parts[i], .ask = g_ui.resume.there);
        ADD(ITEM_BACK, UI_BACK);
        break;
    case PAGE_LOAD:
    case PAGE_SAVE:
        for (int i = 0; i < UI_SLOTS; i++)
            ADD(ITEM_ACTION, UI_STRINGS, i, page == PAGE_SAVE ? UI_DO_SAVE : UI_DO_LOAD,
                .off = page == PAGE_LOAD && !g_ui.slots[i].there, .ask = page == PAGE_SAVE && g_ui.slots[i].there,
                .place = &g_ui.slots[i]);
        ADD(ITEM_BACK, UI_BACK);
        break;
    case PAGE_OPTIONS:
        ADD(ITEM_SETTING, UI_TIME, SETTING_TIME);
        ADD(ITEM_SETTING, UI_LANGUAGE, SETTING_LANGUAGE);
        ADD(ITEM_SETTING, UI_PICTURE, SETTING_PICTURE);
        ADD(ITEM_SETTING, UI_SIZE, SETTING_SIZE);
        ADD(ITEM_BACK, UI_BACK);
        break;
    case PAGE_SURE:
        ADD(ITEM_BACK, UI_NO);
        ADD(ITEM_ACTION, UI_YES, g_asked.number, g_asked.action);
        break;
    }
#undef ADD
    return count;
}

static void Open(Page page) {
    Item items[MAX_ITEMS];
    if (g_depth == MAX_DEPTH)
        return;
    g_trail[g_depth].page = page;
    g_trail[g_depth].picked = 0;
    const int count = PageItems(page, items);
    while (g_trail[g_depth].picked < count - 1 && items[g_trail[g_depth].picked].off)
        g_trail[g_depth].picked++;
    g_depth++;
}

void UiOpenTitle(void) {
    g_depth = 0;
    g_news = UI_STRINGS;
    Open(PAGE_TITLE);
}

void UiOpenGameMenu(void) {
    g_depth = 0;
    g_news = UI_STRINGS;
    Open(PAGE_GAME);
}

void UiSay(UiString news) { g_news = news; }

/* ---- where things are ------------------------------------------------------------------ */

enum {
    ROW_X = 20, ROW_WIDTH = 280, ROW_TOP = 46, ROW_HEIGHT = 28, ROW_STEP = 32,
    ROW_TEXT = (ROW_HEIGHT - CANVAS_TEXT_HEIGHT) / 2,
    NEWS_Y = 220,
};

static int RowAt(int x, int y, int count) {
    int row = (y - ROW_TOP) / ROW_STEP;
    return x >= ROW_X && x < ROW_X + ROW_WIDTH && y >= ROW_TOP && row < count ? row : -1;
}

/* ---- presses ------------------------------------------------------------------------------ */

static UiAction Change(int setting, int step) {
    UiSettings *s = &g_ui.settings;
    switch (setting) {
    case SETTING_TIME: s->unlimited = !s->unlimited; break;
    case SETTING_LANGUAGE:
        s->language = (UiLanguage)((s->language + UI_LANGUAGES + step) % UI_LANGUAGES);
        return UI_DO_LANGUAGE;
    case SETTING_PICTURE: s->picture_on_top = !s->picture_on_top; break;
    default: s->size = (s->size + 3 + step) % 3; break;
    }
    return UI_DO_SETTINGS;
}

static UiAction Back(void) {
    if (g_depth > 1) {
        g_depth--;
        return UI_NOTHING;
    }
    return g_trail[0].page == PAGE_GAME ? UI_DO_RETURN : UI_NOTHING;
}

UiAction UiStep(const UiInput *input, int *number) {
    Item items[MAX_ITEMS];
    const int count = PageItems(g_trail[g_depth - 1].page, items);
    int *picked = &g_trail[g_depth - 1].picked, step = 1;
    bool ok = input->ok;
    if (input->up || input->down || input->left || input->right || input->ok || input->back || input->tapped)
        g_news = UI_STRINGS;
    if (input->back)
        return Back();
    for (int tries = 0; (input->up || input->down) && tries < count; tries++) {
        *picked = (*picked + (input->down ? 1 : count - 1)) % count;
        if (!items[*picked].off)
            break;
    }
    if (input->tapped) {
        int row = RowAt(input->x, input->y, count);
        if (row < 0 || items[row].off)
            return UI_NOTHING;
        *picked = row;
        ok = true;
    }
    const Item *item = &items[*picked];
    if (item->kind == ITEM_SETTING && (input->left || input->right)) {
        step = input->left ? -1 : 1;
        ok = true;
    }
    if (!ok || item->off)
        return UI_NOTHING;
    switch (item->kind) {
    case ITEM_PAGE: Open((Page)item->number); return UI_NOTHING;
    case ITEM_BACK: return Back();
    case ITEM_SETTING: return Change(item->number, step);
    default: break;
    }
    if (item->ask) {
        g_asked = *item;
        Open(PAGE_SURE);
        return UI_NOTHING;
    }
    if (g_trail[g_depth - 1].page == PAGE_SURE)
        g_depth--;
    *number = item->number;
    return item->action;
}

/* ---- drawing the menu ---------------------------------------------------------------------- */

static void PlaceText(const UiPlace *place, char *text, size_t size) {
    static const UiString kParts[UI_PARTS] = {UI_PART1, UI_PART2, UI_PART3};
    if (place->there)
        snprintf(text, size, "%s  %02d:%02d", Text(kParts[place->part]), place->clock / 60 % 60, place->clock % 60);
    else
        snprintf(text, size, "%s", Text(UI_EMPTY));
}

static UiString SettingText(int setting) {
    static const UiString kSizes[3] = {UI_EXACT, UI_FITTED, UI_STRETCHED};
    const UiSettings *s = &g_ui.settings;
    return setting == SETTING_TIME      ? (s->unlimited ? UI_UNLIMITED : UI_REAL_TIME)
           : setting == SETTING_PICTURE ? (s->picture_on_top ? UI_TOP : UI_BOTTOM)
                                        : kSizes[s->size % 3];
}

void UiDrawMenu(Canvas *c) {
    static const UiString kTitles[] = {UI_MENU, UI_MENU, UI_START, UI_LOAD, UI_SAVE, UI_OPTIONS, UI_SAVE_OVER};
    const Page page = g_trail[g_depth - 1].page;
    const int picked = g_trail[g_depth - 1].picked;
    Item items[MAX_ITEMS];
    const int count = PageItems(page, items);
    char text[96];
    c->language = g_ui.settings.language;
    CanvasFill(c, 0, 0, c->width, c->height, kBack);
    UiString title = kTitles[page];
    if (page == PAGE_SURE && g_asked.action == UI_DO_START)
        title = UI_START_AGAIN;
    CanvasTextCentred(c, 0, c->width, 18, Text(title), kGold);
    for (int i = 0; i < count; i++) {
        const Item *item = &items[i];
        const int y = ROW_TOP + i * ROW_STEP, right = ROW_X + ROW_WIDTH - 12;
        const uint16 ink = item->off ? kMuted : kInk;
        CanvasBox(c, ROW_X, y, ROW_WIDTH, ROW_HEIGHT, i == picked ? kPicked : kPanel, i == picked ? kPickedEdge : kEdge);
        if (item->label == UI_STRINGS)
            snprintf(text, sizeof(text), "%d", item->number + 1);
        else
            snprintf(text, sizeof(text), "%s", Text(item->label));
        CanvasText(c, ROW_X + 12, y + ROW_TEXT, text, ink);
        if (item->kind == ITEM_SETTING && item->number == SETTING_LANGUAGE) {
            CanvasLanguageName(c, right, y + ROW_TEXT, g_ui.settings.language, kGold);
            continue;
        }
        text[0] = 0;
        if (item->kind == ITEM_SETTING)
            snprintf(text, sizeof(text), "%s", Text(SettingText(item->number)));
        else if (item->place && (item->place->there || page != PAGE_TITLE))
            PlaceText(item->place, text, sizeof(text));
        else if (page == PAGE_PARTS && item->off)
            snprintf(text, sizeof(text), "%s", Text(UI_NOT_THERE));
        CanvasText(c, right - CanvasTextWidth(c, text), y + ROW_TEXT, text, item->off ? kMuted : kGold);
    }
    if (page == PAGE_TITLE && !g_ui.parts[0] && !g_ui.parts[1] && !g_ui.parts[2]) {
        CanvasTextCentred(c, 0, c->width, NEWS_Y - 10, Text(UI_NO_GAME), kGold);
        CanvasTextCentred(c, 0, c->width, NEWS_Y + 5, Text(UI_NO_GAME_HOW), kInk);
    } else if (g_news != UI_STRINGS) {
        CanvasTextCentred(c, 0, c->width, NEWS_Y, Text(g_news), kGold);
    }
}

/* ---- round the picture ------------------------------------------------------------------------ */

enum { SCREEN_WIDTH = 320, SCREEN_HEIGHT = 240, HALF = SCREEN_HEIGHT / 2 };

UiButton UiButtonAt(int x, int y, bool strips) {
    if (!strips)
        return x >= UI_BACK_X - UI_BACK_ROUND && y >= UI_BACK_Y - UI_BACK_ROUND ? UI_BUTTON_B : UI_NO_BUTTON;
    if (x < UI_STRIP)
        return y < HALF ? UI_BUTTON_MENU : UI_BUTTON_B;
    if (x >= SCREEN_WIDTH - UI_STRIP)
        return y < HALF ? UI_BUTTON_SCREEN : UI_BUTTON_START;
    return UI_NO_BUTTON;
}

/* A label goes down its button, a character at a time, where it doesn't fit across. */
static void TallLabel(Canvas *c, int x, int y, int width, int height, const char *text, uint16 ink) {
    if (CanvasTextWidth(c, text) <= width - 4) {
        CanvasTextCentred(c, x, width, y + (height - CANVAS_TEXT_HEIGHT) / 2, text, ink);
        return;
    }
    const bool wide = c->language == UI_JAPANESE && (uint8)text[0] >= 0x80, utf8 = c->language != UI_JAPANESE;
    char one[5];
    int count = 0, length = (int)strlen(text);
    for (int at = 0; at < length; count++)
        at += wide ? 2 : utf8 && (uint8)text[at] >= 0xE0 ? 3 : 1;
    int row = y + (height - count * (CANVAS_TEXT_HEIGHT + 1)) / 2;
    for (int at = 0; at < length; row += CANVAS_TEXT_HEIGHT + 1) {
        int bytes = wide ? 2 : utf8 && (uint8)text[at] >= 0xE0 ? 3 : 1;
        memcpy(one, text + at, (size_t)bytes);
        one[bytes] = 0;
        at += bytes;
        CanvasTextCentred(c, x, width, row, one, ink);
    }
}

static void StripButton(Canvas *c, int x, int y, const char *text, bool lit, bool pressed) {
    CanvasBox(c, x + 1, y + 1, UI_STRIP - 2, HALF - 2, pressed ? kPicked : kPanel, lit ? kPickedEdge : kEdge);
    TallLabel(c, x, y, UI_STRIP, HALF, text, lit ? kGold : kInk);
}

void UiDrawTouchScreen(Canvas *c, bool picture, bool strips, bool waiting, UiButton pressed) {
    c->language = g_ui.settings.language;
    CanvasFill(c, 0, 0, c->width, c->height, picture ? 0 : kBlack);
    if (!picture) {
        CanvasBox(c, UI_STRIP + 2, 8, SCREEN_WIDTH - UI_STRIP * 2 - 4, SCREEN_HEIGHT - 16, kBack, kEdge);
        CanvasTextCentred(c, 0, SCREEN_WIDTH, HALF - 16, Text(UI_TOUCH_HERE), kMuted);
        CanvasTextCentred(c, 0, SCREEN_WIDTH, HALF + 4, "A / L / R: OK", kMuted);
    }
    if (!strips) {
        const bool down = pressed == UI_BUTTON_B;
        CanvasBox(c, UI_BACK_X, UI_BACK_Y, UI_BACK_WIDTH, UI_BACK_HEIGHT, down ? kPicked : kPanel, down ? kPickedEdge : kInk);
        TallLabel(c, UI_BACK_X, UI_BACK_Y, UI_BACK_WIDTH, UI_BACK_HEIGHT, Text(UI_BACK), kInk);
        return;
    }
    StripButton(c, 0, 0, Text(UI_MENU), false, pressed == UI_BUTTON_MENU);
    StripButton(c, 0, HALF, "B", false, pressed == UI_BUTTON_B);
    StripButton(c, SCREEN_WIDTH - UI_STRIP, 0, Text(UI_SCREEN), false, pressed == UI_BUTTON_SCREEN);
    StripButton(c, SCREEN_WIDTH - UI_STRIP, HALF, waiting ? Text(UI_GO_ON) : "START", waiting, pressed == UI_BUTTON_START);
}

void UiDrawTopScreen(Canvas *c, const uint16 *title, int part) {
    static const UiString kParts[UI_PARTS] = {UI_PART1, UI_PART2, UI_PART3};
    enum { PART_Y = 162 };  /* under the logo, over the mountains */
    c->language = g_ui.settings.language;
    if (title)
        CanvasPicture(c, title);
    else
        CanvasFill(c, 0, 0, c->width, c->height, kBlack);
    if (part >= 0)
        CanvasTextCentred(c, 0, c->width, PART_Y, Text(kParts[part]), kGold);
}

void UiDrawNotice(Canvas *c, UiString text) {
    c->language = g_ui.settings.language;
    const int width = CanvasTextWidth(c, Text(text)) + 32, height = 32;
    CanvasBox(c, (c->width - width) / 2, (c->height - height) / 2, width, height, kPanel, kEdge);
    CanvasTextCentred(c, 0, c->width, (c->height - CANVAS_TEXT_HEIGHT) / 2, Text(text), kGold);
}

void UiDrawToast(Canvas *c, UiString text) {
    c->language = g_ui.settings.language;
    const int width = CanvasTextWidth(c, Text(text)) + 16, height = 20, y = 12;  /* clear of the game's text */
    CanvasBox(c, (c->width - width) / 2, y, width, height, kPanel, kPickedEdge);
    CanvasTextCentred(c, 0, c->width, y + (height - CANVAS_TEXT_HEIGHT) / 2, Text(text), kGold);
}
