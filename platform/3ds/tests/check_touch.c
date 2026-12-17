/* Plays a part by touch alone, on a PC, and sees that each touch does what it should.
 *
 * usage: check_touch <data dir> <part> <language> <frames>
 *
 * Touches land at random, on the scene or on one of the choices, some stay for seconds and some are
 * dragged. With the picture under the stylus a touch is at most one press of A, and on a list it
 * picks the choice it landed on. Where the stylus only points it never presses, and the choice it's
 * on is picked out; there A is pressed now and then as a button would, to get through the story. */
#include <stdio.h>
#include <stdlib.h>

#include "../runtime/touch.c"
#include "common_rtl.h"
#include "rt.h"
#include "rt_game.h"

static uint32 g_seed;
static int Random(int below) {
    g_seed = g_seed * 1664525u + 1013904223u;
    return (int)((g_seed >> 16) % (uint32)below);
}

static bool ListOpen(void) { return g_choice_asked <= SETTLE_FRAMES; }
static int Choice(void) { return WramRead16(g_ram, WRAM_CHOICE); }

static int Play(const char *part, const char *language, int frames, bool presses) {
    enum { REACH = 24, CLOSING = 30 };  /* frames for the steps to any choice, and for a list to go once it's answered */
    const char *error = "";
    if (!RtLoadPart(part, language, &error)) {
        fprintf(stderr, "%s\n", error);
        return 1;
    }
    int touches = 0, doubles = 0, strays = 0, picks = 0, wrong = 0, missed = 0, clock = 0;
    g_seed = 1;
    for (int frame = 0; frame < frames && !RtPartEnded();) {
        const int count = WramRead16(g_ram, WRAM_CHOICES);
        const bool list = ListOpen() && count > 0 && count <= 4;
        const int want = list ? Random(count) : -1;
        int x = list ? (want & 2 ? 140 : 30) + Random(64) : 16 + Random(222);
        int y = list ? (want & 1 ? 192 : 174) + Random(8) : 16 + Random(128);
        const int stay = Random(4) ? 2 + Random(8) : 60 + Random(120), drag = !list && Random(3) == 0 ? Random(5) - 2 : 0;
        int pressed = 0, picked = -1;
        bool was = false, reached = false;
        const int settled = stay + 6 + (list ? REACH : 0);
        for (int i = 0; i < settled + CLOSING; i++, frame++) {
            const bool down = i < stay;
            const int before = Choice();
            if (down)
                x += drag;
            TouchSet(down, x, y, presses);
            /* (a list that's answered goes, and another may come while the stylus is still there) */
            RtRunFrame(!presses && i == settled ? 0x0080 : 0);
            if (g_held && !was) {
                pressed++;
                picked = before;
            }
            was = g_held;
            reached |= list && i < settled && Choice() == want;
        }
        touches++;
        doubles += pressed > 1;
        strays += !presses && pressed > 0;
        if (list) {
            picks++;
            wrong += presses && pressed && picked != want;
            missed += presses ? !pressed : !reached;
        }
        clock = RtClockFrames() / 60;
    }
    printf("%s, %s: %d touches, %d pressed more than once, %d that shouldn't have; %d on a list, %d wrong, %d missed; to %02d:%02d\n",
           part, presses ? "pressing" : "pointing", touches, doubles, strays, picks, wrong, missed, clock / 60, clock % 60);
    return doubles || strays || wrong;
}

int main(int argc, char **argv) {
    if (argc != 5) {
        fprintf(stderr, "usage: check_touch <data dir> <part> <language> <frames>\n");
        return 2;
    }
    RtSetDataDir(argv[1]);
    return Play(argv[2], argv[3], atoi(argv[4]), true) | Play(argv[2], argv[3], atoi(argv[4]), false);
}
