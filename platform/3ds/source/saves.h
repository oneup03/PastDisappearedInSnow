#pragma once
#include "types.h"
#include "ui.h"

/* What's kept on the SD card, in saves/ beside the game: the settings, where the player was, three
 * places they've saved, and the score, in the same file as the PC version's. */

enum { PLACE_RESUME, PLACE_SLOT };  /* a slot is PLACE_SLOT + its number */

/* The settings and places into g_ui, and the score into the runtime. */
void SavesInit(const char *data_dir);
void SavesExit(void);

void SettingsSave(void);

/* Where the game is now, as a place. Later does the writing on another thread, so the game needn't
 * wait, and does nothing if it's still busy with the last one. */
bool PlaceSave(int place);
void PlaceSaveLater(int place);
/* Reads a place. The machine's state is at *state, until the next call here. */
bool PlaceRead(int place, const void **state, size_t *size);
void PlaceForget(int place);

/* The score, if it has changed. */
void ScoreSave(void);
