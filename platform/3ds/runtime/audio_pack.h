#pragma once

/* Gets a part's recording and cue files ready to play, which takes a moment: with the part itself,
 * rather than at its first frame. Without them there are only the game's own sounds. */
void AudioPackLoad(int part);
