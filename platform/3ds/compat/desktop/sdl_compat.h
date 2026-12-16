#pragma once
#include "types.h"

/* There's no keyboard: src/title.c finds no key down. */
#define SNESRECOMP_SDL3 1
static inline const bool *SDL_GetKeyboardState(int *count) {
    static const bool none[1];
    *count = 1;
    return none;
}
