#pragma once
#include "types.h"

/* Writes what the runtime would play to raw files, 32 kHz stereo: the broadcast to `path`, and the
 * game's own sounds to `path` with ".own" after it. */
bool HostSoundOpen(const char *path);
/* A frame of the game's worth, at the speed playback asked for. */
void HostSoundFrame(void);
void HostSoundClose(void);
