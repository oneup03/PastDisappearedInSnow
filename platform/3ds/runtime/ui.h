#pragma once
#include "canvas.h"
#include "types.h"
#include "ui_strings.h"

/* The 3DS version's own screens: the title's menu, the one in the game, and what's round the
 * picture. Nothing here touches the console, so it can all be seen on a PC. */

enum { UI_PARTS = 3, UI_SLOTS = 3 };

/* What the player has chosen, which is kept on the SD card. */
typedef struct UiSettings {
    UiLanguage language;
    bool unlimited;      /* time waits for the player */
    bool picture_on_top;
    int size;            /* a VideoSize */
} UiSettings;

/* Somewhere in the story that can be gone back to. */
typedef struct UiPlace {
    bool there;
    int part;
    int clock;  /* seconds */
} UiPlace;

/* What the screens need to know, kept up to date by the caller. */
typedef struct UiModel {
    UiSettings settings;
    bool parts[UI_PARTS];      /* whether the SD card has them */
    UiPlace resume;            /* where they last were */
    UiPlace slots[UI_SLOTS];
} UiModel;
extern UiModel g_ui;

typedef struct UiInput {
    bool up, down, left, right, ok, back;  /* pressed just now */
    bool tapped;                           /* the touch screen, just now, at x, y */
    int x, y;
} UiInput;

typedef enum UiAction {
    UI_NOTHING,
    UI_DO_CONTINUE,  /* from g_ui.resume */
    UI_DO_START,     /* a part, by number */
    UI_DO_LOAD,      /* a slot */
    UI_DO_SAVE,      /* a slot */
    UI_DO_RETURN,    /* to the game */
    UI_DO_LEAVE,     /* the game, for the title */
    UI_DO_SETTINGS,  /* they've changed */
    UI_DO_LANGUAGE,  /* so has the language, which the game's text is to follow */
    UI_DO_QUIT,
} UiAction;

void UiOpenTitle(void);
void UiOpenGameMenu(void);
/* A line of news for the open menu, until the next press. */
void UiSay(UiString news);
/* What the player's presses ask for. number: which part or slot. */
UiAction UiStep(const UiInput *input, int *number);
/* The open menu, over the whole of the touch screen. */
void UiDrawMenu(Canvas *touch);

/* ---- round the picture */

/* How wide the buttons at each side of the touch screen are. With room beside the picture they're as
 * wide as that. Without, they go over its edges, to be shown see-through: the game leaves 11 of its
 * pixels blank outside its frame, which is about 14 of the screen's, so they cover nothing there.
 * Those answer a little further in as well, on the frame. */
enum { UI_STRIP = 32, UI_STRIP_OVER = 14, UI_STRIP_ROUND = 4 };
typedef enum UiButton { UI_NO_BUTTON, UI_BUTTON_SCREEN, UI_BUTTON_START, UI_BUTTON_MENU, UI_BUTTON_BACK } UiButton;
UiButton UiButtonAt(int x, int y, bool room);

/* The touch screen in the game. picture: it's there, and the canvas goes over it; otherwise this is
 * a pad to touch in its place. room: whether there is any beside the picture for the buttons.
 * waiting: time is. pressed: a button that's down. */
void UiDrawTouchScreen(Canvas *touch, bool picture, bool room, bool waiting, UiButton pressed);

/* The top screen when the picture isn't there. title: as big as it is, or NULL. part: or -1. */
void UiDrawTopScreen(Canvas *top, const uint16 *title, int part);

/* A line in the middle of a screen, such as UI_LOADING. */
void UiDrawNotice(Canvas *screen, UiString text);
/* A short notice over the top of the picture. */
void UiDrawToast(Canvas *screen, UiString text);
