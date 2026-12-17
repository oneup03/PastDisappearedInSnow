#pragma once
#include "types.h"

/* The stylus: see touch.c. Where it is on the picture this frame, in the picture's pixels, or not
 * down at all. Places off the picture are for the caller to keep to itself. */
void TouchSet(bool down, int x, int y);
