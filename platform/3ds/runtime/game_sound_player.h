#pragma once
#include "types.h"

/* The game's own sounds, as the PC version exported them (src/export_3ds.c), played as the sound
 * chip's driver would: one effect and one tune at a time. */

/* Reads a part's, and has them ready to play. False if the file isn't there: then it's silent. */
bool GameSoundsLoad(const char *part);

/* What the game has put in the driver's port. */
void GameSoundAsk(bool music, uint8 number);

/* Which of its two banks of sounds the game is using. */
void GameSoundsBank(bool second);

/* ---- from the platform */

/* Memory that the sound hardware can play from. */
void *SoundMemory(size_t size);
void SoundMemoryFree(void *at);
void SoundMemoryFlush(const void *at, size_t size);

enum { SOUND_EFFECT, SOUND_MUSIC, SOUND_VOICES };
/* Plays 32 kHz samples on a voice from its start, in place of what it was playing. */
void SoundPlay(int voice, const int16 *pcm, int samples, int channels);
void SoundStop(int voice, bool fade);
