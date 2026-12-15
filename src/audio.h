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
 * the recording's are the game's own, but up to two seconds later than this game's, and with the
 * recorded player's presses among them. So there too they come off, by the times a trace of the
 * game gives for them ("typed =" and "sounded =" in the cue file), and once a stretch is rendered
 * the game makes them itself, in step with its own text: the text sounds, the cursor's blips, the
 * alarm and the jingles. A long effect or a tune the cleaning can't take off stays the recording's. */
bool AudioRecordingCoversMusic(const uint8 *ram, int music);
bool AudioRecordingCoversEffect(const uint8 *ram, int sound);

/* For traces: where the recording is by the clock, and whether this is a scripted stretch. */
bool AudioTraceMedia(const uint8 *ram, double *media);

/* "recording" or "rom". */
void AudioSetSource(const char *source);

void AudioShutdown(void);
