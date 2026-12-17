/* Runs on the console (or in an emulator, which is quicker to look at): draws the game's pictures
 * with the GPU and on the CPU, compares them, and writes what it finds to check.txt.
 * `make check` builds it. START goes on to the next part. */
#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "picture.h"
#include "rt.h"
#include "video.h"

#define DATA_DIR "sdmc:/3ds/PastVanishedSnow"

u32 __stacksize__ = 512 * 1024;

/* As in check_picture.c: the GPU adds and dims in 8 bits, the CPU in 5. */
enum { TOLERANCE = 6, FRAMES_A_PART = 30000, EVERY = 20, MAX_SAVED = 6 };

static uint32 g_gpu[PIC_WIDTH * PIC_HEIGHT], g_cpu[PIC_WIDTH * PIC_HEIGHT];

static void Save(const char *part, int frame) {
    char path[96];
    snprintf(path, sizeof(path), DATA_DIR "/check_%s_%05d.bin", part, frame);
    FILE *f = fopen(path, "wb");
    if (f) {
        fwrite(g_cpu, 1, sizeof(g_cpu), f);
        fwrite(g_gpu, 1, sizeof(g_gpu), f);
        fclose(f);
    }
}

static void Check(const char *part, FILE *log) {
    const char *error = "";
    int compared = 0, wrong = 0, worst = 0, saved = 0;
    if (!RtLoadPart(part, "en", &error)) {
        fprintf(log, "%s: %s\n", part, error);
        return;
    }
    Canvas *canvas = VideoCanvas(VIDEO_BOTTOM);
    CanvasFill(canvas, 0, 0, canvas->width, canvas->height, CANVAS_RGB(0, 0, 0));
    CanvasTextCentred(canvas, 0, canvas->width, 100, "Checking the picture, as fast as it goes:", CANVAS_RGB(255, 255, 255));
    CanvasTextCentred(canvas, 0, canvas->width, 116, "so the game's clock runs fast too.", CANVAS_RGB(255, 255, 255));
    VideoCanvasChanged(VIDEO_BOTTOM);
    for (int frame = 0; frame < FRAMES_A_PART && aptMainLoop(); frame++) {
        hidScanInput();
        if (hidKeysDown() & KEY_START)
            break;
        RtRunFrame(0);
        VideoShow(VIDEO_TOP, VIDEO_EXACT, true);
        if (frame % EVERY != 0 || VideoPictureOnCpu())
            continue;
        VideoReadPicture(g_gpu);
        PictureDraw(g_cpu);
        int off = 0, pixels = 0;
        for (int i = 0; i < PIC_WIDTH * PIC_HEIGHT; i++) {
            if (g_gpu[i] == g_cpu[i])
                continue;
            for (int c = 8; c < 32; c += 8) {
                int d = abs((int)(g_gpu[i] >> c & 0xFF) - (int)(g_cpu[i] >> c & 0xFF));
                off = d > off ? d : off;
            }
            pixels++;
        }
        compared++;
        worst = off > worst ? off : worst;
        if (off > TOLERANCE) {
            wrong++;
            if (saved++ < MAX_SAVED) {
                fprintf(log, "%s frame %d: %d pixels off, by up to %d\n", part, frame, pixels, off);
                Save(part, frame);
            }
        }
    }
    fprintf(log, "%s: %d compared, %d wrong, worst %d\n", part, compared, wrong, worst);
    fprintf(stderr, "%s: %d compared, %d wrong, worst %d\n", part, compared, wrong, worst);
    fflush(log);
}

int main(void) {
    gfxInitDefault();
    consoleDebugInit(debugDevice_SVC);
    RtSetDataDir(DATA_DIR);
    FILE *log = fopen(DATA_DIR "/check.txt", "w");
    if (log && VideoInit()) {
        Check("zen", log);
        Check("chu", log);
        Check("kou", log);
        VideoExit();
    }
    if (log)
        fclose(log);
    fprintf(stderr, "check: done\n");
    gfxExit();
    return 0;
}
