#pragma once
#include "types.h"

/* The broadcast's sound on its way out: src/audio.c puts it in through SDL's names, in step with the
 * game, and the sound hardware's side takes it out whenever it wants some. One thread each side. */

/* `samples` of 32 kHz stereo, with silence for what isn't there. Faded by the gain last set, which
 * is come to gradually over the samples taken. */
void AudioStreamPull(int16 *out, int samples);

/* While the game is paused: nothing is taken, and silence is heard. */
void AudioStreamPause(bool paused);

/* Times it has run out part way, since the start: each is a click or a gap. */
int AudioStreamGaps(void);

/* How fast it should play, near 1: what keeps it with the game's clock. */
float AudioStreamRatio(void);
