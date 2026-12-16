#pragma once
#include <stddef.h>

#include "types.h"

/* A file in the data folder. On the PC, beside the executable. */
bool snesrecomp_exe_dir_path(const char *leaf, char *path, size_t size);
