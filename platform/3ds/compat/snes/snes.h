#pragma once
#include "types.h"
#include "snes/ppu.h"

typedef struct Snes {
    bool disableRender;
} Snes;

extern Snes *g_snes;
