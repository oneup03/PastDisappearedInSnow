/* Every fopen in the program comes through here (see LDFLAGS). libctru asks the SD card for a file
 * as stdio does, 1 KB at a time, and an Old 3DS takes about 10 ms over each: the fonts alone are over
 * a thousand. A bigger buffer makes that a few dozen. */
#include <stdio.h>

enum { BUFFER = 64 * 1024 };

FILE *__real_fopen(const char *path, const char *mode);
FILE *__wrap_fopen(const char *path, const char *mode);

FILE *__wrap_fopen(const char *path, const char *mode) {
    FILE *f = __real_fopen(path, mode);
    if (f)
        setvbuf(f, NULL, _IOFBF, BUFFER);
    return f;
}
