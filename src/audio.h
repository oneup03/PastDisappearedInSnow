#pragma once
#include <stdbool.h>

#include "types.h"

/* The broadcast's radio audio, from the player's recordings. See src/audio.c. */

/* Pull audio/<part>.mp3 out of any recordings beside the launched ROM. */
void AudioImportRecordings(const char *search_dir, const char *audio_dir);

/* Which parts' recordings are in a folder, known by size, by part number. */
void AudioFindRecordings(const char *search_dir, bool found[3]);

/* Choose the audio folder. No file there means ROM sound only. */
void AudioSetDirectory(const char *audio_dir);

/* Once per frame, at the frame boundary. */
void AudioOnFrame(const uint8 *ram, int part, bool clock_held, bool turbo);

/* Whether the game's own sound should stay silent right now, because the recording already has
 * it. While the player is acting, the recorded player's sounds are someone else's actions, and
 * come off the recording as far as they can: the game makes all of its own. In a scripted stretch
 * the recording's are the game's own, at the original's pace: its jingles stay, and so does any
 * effect the cleaning can't take off. The text sounds and the cursor's blips do come off there,
 * so the game makes those itself, in step with its own text and the player's own presses. */
bool AudioRecordingCoversMusic(const uint8 *ram);
bool AudioRecordingCoversEffect(const uint8 *ram, int sound);

/* "recording" or "rom". */
void AudioSetSource(const char *source);

void AudioShutdown(void);
