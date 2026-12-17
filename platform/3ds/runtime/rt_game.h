#pragma once
#include "types.h"

/* Parts of the PC version that src/ calls and this version doesn't have yet: see rt_game.c. */
void RtGameSetLanguage(const char *language);

/* Whether the part has run to its end since this was last asked. */
bool RtPartEnded(void);
