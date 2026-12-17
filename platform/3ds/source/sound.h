#pragma once
#include "types.h"

/* Plays the runtime's sound: the broadcast from runtime/audio_stream.c on one of the DSP's voices,
 * and the game's own on two more. False if there's no sound hardware to be had. */
bool SoundInit(void);
void SoundExit(void);

/* Holds the game's own sounds where they are. The broadcast has AudioStreamPause. */
void SoundPause(bool paused);
