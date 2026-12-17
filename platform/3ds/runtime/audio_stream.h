#pragma once
#include "types.h"

/* The broadcast's sound on its way out: src/audio.c puts it in through SDL's names, in step with the
 * game, and the sound hardware's side takes it out whenever it wants some. One thread each side. */

/* `samples` of 32 kHz stereo, with silence for what isn't there. Faded by the gain last set, which
 * is come to gradually over the samples taken. */
void AudioStreamPull(int16 *out, int samples);

/* How fast it should play, near 1: what keeps it with the game's clock. */
float AudioStreamRatio(void);
