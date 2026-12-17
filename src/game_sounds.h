#pragma once
#include <stdbool.h>

#include "types.h"

/* Renders the game's own sounds from its ROM image, for the 3DS version, which has no sound chip
 * to emulate. See src/game_sounds.c. */

enum {
    GAME_SOUND_RATE = 32000,
    GAME_SOUND_CHANNELS = 2,
    GAME_SOUND_BANKS = 2,     /* a part's music and samples; Chuuhen changes to the second at 44:14 */
    GAME_SOUND_EFFECTS = 64,  /* numbers below these: past the end of its lists the driver makes noise */
    GAME_SOUND_MUSIC = 16,
};

/* Starts the sound chip with a part's sounds in it. False if the image has no such bank. */
bool GameSoundsStart(const uint8 *image, int bank);

/* One sound from its start until it's silent, or for `most` samples: to free, or NULL if there's none
 * by that number. At 32 kHz. *ended says whether it came to its own end. */
int16 *GameSoundRender(bool music, int number, long most, long *samples, bool *ended);

void GameSoundsStop(void);
