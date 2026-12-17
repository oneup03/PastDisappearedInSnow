#pragma once
#include <stdbool.h>

/* Writes what the 3DS version needs, made from the player's own files, under <dir>/3ds: see
 * src/export_3ds.c. False if something couldn't be written. */
bool Export3ds(const char *dir);
