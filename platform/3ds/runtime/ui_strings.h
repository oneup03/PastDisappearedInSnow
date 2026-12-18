#pragma once
#include "types.h"

/* What the 3DS version's own screens say, in the game's languages. */
typedef enum UiString {
    UI_CONTINUE, UI_START, UI_LOAD, UI_SAVE, UI_OPTIONS, UI_QUIT, UI_CARRY_ON, UI_LEAVE, UI_BACK, UI_GO_BACK, UI_PART1,
    UI_PART2, UI_PART3, UI_TIME, UI_REAL_TIME, UI_UNLIMITED, UI_LANGUAGE, UI_PICTURE, UI_TOP, UI_BOTTOM,
    UI_SIZE, UI_EXACT, UI_FITTED, UI_STRETCHED, UI_EMPTY, UI_SAVE_OVER, UI_START_AGAIN, UI_YES, UI_NO,
    UI_SAVED, UI_NOT_SAVED, UI_NOT_LOADED, UI_LOADING, UI_HOLDING, UI_ASK_MOVE_ON, UI_NOT_THERE, UI_TOUCH_HERE, UI_NO_GAME,
    UI_NO_GAME_HOW, UI_GO_ON, UI_SCREEN, UI_MENU,
    UI_STRINGS
} UiString;

typedef enum UiLanguage { UI_ENGLISH, UI_JAPANESE, UI_CHINESE, UI_LANGUAGES } UiLanguage;

/* The folder under translation/, or "ja". */
const char *UiLanguageKey(UiLanguage language);

/* In the language's own encoding, for CanvasText: Shift-JIS for Japanese, otherwise UTF-8. */
const char *UiText(UiLanguage language, UiString string);
