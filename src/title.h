#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "types.h"

/* A part's image has loaded. The session's first part gets a title screen that waits. Any other
 * start is kept dark until the game has checked the time. */
void TitleOnImageLoaded(int part, bool first);

/* Whether the game's picture is hidden while it checks the time: by the title, or by the dark. */
bool TitleIsCovering(void);

/* While the title waits: the clock holds, and START or a click carries on. */
bool TitleIsWaiting(void);
void TitleOnFrame(uint8 *ram);

/* A save state was loaded over it. */
void TitleCancel(void);

/* SnesDesktopHostGame.publish_native_field. */
void TitlePublishField(uint8_t *field, unsigned number);

/* The title screen by itself, as a picture: B,G,R,A, at the game's 256x224 or anything up to 400
 * across, which has more of the sky and the mountains in it. */
void TitleDrawScreen(uint8_t *field, int width, int height);

/* The English for the game's title card: logo and subtitle into a cleared 256x224 B,G,R,A
 * field, centred, from the top. Pixels left with alpha 0 are untouched. */
void TitleDrawCard(uint8_t *field, const char *logo, const char *subtitle);
