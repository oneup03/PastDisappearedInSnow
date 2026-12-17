/* The 3DS version. So far: pick a part, and play it with its sound, with the picture on either
 * screen. No touch, saves or menus yet. The game is the player's own, read from the SD card. */
#include <3ds.h>
#include <citro3d.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "rt.h"
#include "rt_game.h"
#include "sound.h"
#include "video.h"

#define DATA_DIR "sdmc:/3ds/PastVanishedSnow"

/* The main thread's stack for a .3dsx; the CIA's is StackSize in its RSF. */
u32 __stacksize__ = 512 * 1024;

enum { PARTS = 3 };
static const char *const kParts[PARTS] = {"zen", "chu", "kou"};
static const char *const kPartNames[PARTS] = {"Zenpen", "Chuuhen", "Kouhen"};

static VideoScreen g_picture_on = VIDEO_TOP;
static PrintConsole g_console;

static double Seconds(u64 ticks) { return (double)ticks / SYSCLOCK_ARM11; }

/* The picture on one screen and text on the other. */
static void SetScreens(void) {
    gfxScreen_t picture = g_picture_on == VIDEO_TOP ? GFX_TOP : GFX_BOTTOM;
    gfxScreen_t text = g_picture_on == VIDEO_TOP ? GFX_BOTTOM : GFX_TOP;
    gfxSetScreenFormat(picture, GSP_BGR8_OES);
    gfxSetDoubleBuffering(picture, true);
    consoleInit(text, &g_console);
}

static u16 ReadPad(void) {
    static const struct {
        u32 key;
        u16 button;
    } kButtons[] = {
        {KEY_B, 0x8000},    {KEY_START, 0x1000}, {KEY_UP, 0x0800}, {KEY_DOWN, 0x0400},
        {KEY_LEFT, 0x0200}, {KEY_RIGHT, 0x0100}, {KEY_A, 0x0080},  {KEY_L, 0x0020},
        {KEY_R, 0x0010},
    };
    u32 held = hidKeysHeld();
    u16 pad = 0;
    for (size_t i = 0; i < sizeof(kButtons) / sizeof(kButtons[0]); i++) {
        if (held & kButtons[i].key)
            pad |= kButtons[i].button;
    }
    return pad;
}

/* The part picked, or -1 to quit. */
static int PickPart(void) {
    bool there[PARTS];
    int at = -1;
    for (int i = PARTS - 1; i >= 0; i--) {
        char path[96];
        struct stat info;
        snprintf(path, sizeof(path), "%s/images/%s.sfc", DATA_DIR, kParts[i]);
        there[i] = stat(path, &info) == 0;
        at = there[i] ? i : at;
    }
    while (aptMainLoop()) {
        hidScanInput();
        u32 keys = hidKeysDown();
        if (keys & KEY_START)
            return -1;
        if (at >= 0 && (keys & KEY_A))
            return at;
        int step = keys & KEY_DOWN ? 1 : keys & KEY_UP ? PARTS - 1 : 0;
        for (int tries = 0; step && at >= 0 && tries < PARTS; tries++) {
            at = (at + step) % PARTS;
            if (there[at])
                break;
        }
        printf("\x1b[H\nPastVanishedSnow\n\n");
        for (int i = 0; i < PARTS; i++)
            printf(" %c %s%s\x1b[K\n", i == at ? '>' : ' ', kPartNames[i], there[i] ? "" : " (not on the SD card)");
        if (at < 0)
            printf("\nExport the game from the PC version\n(see README.txt), and copy it to\n%s/\n", DATA_DIR);
        printf("\n%sSTART: quit\n", at < 0 ? "" : "A: play   ");
        gspWaitForVBlank();
    }
    return -1;
}

/* How many frames to run before the next refresh, to keep time. The screen refreshes 59.83 times
 * a second and the game's clock runs at 60.10, so it's one, and now and then two. */
typedef struct Pacer {
    u64 start;
    u32 frames;
} Pacer;

static int FramesDue(Pacer *pacer) {
    static const double kRate = 60.0988;
    enum { LOST = 15 };  /* this far behind, it was the HOME Menu or sleep: don't catch up */
    u64 now = svcGetSystemTick();
    double behind = pacer->start ? Seconds(now - pacer->start) * kRate - pacer->frames : LOST;
    if (behind >= LOST || behind < -LOST) {
        pacer->start = now;
        pacer->frames = 0;
        behind = 1;
    }
    int due = behind >= 2.5 ? 3 : behind >= 1.5 ? 2 : behind > -0.5 ? 1 : 0;
    pacer->frames += (u32)due;
    return due;
}

/* A line of times on the text screen, once a second. */
static void Status(int part, double game_ms, int frames) {
    static double game, build, gpu, worst;
    static int count, shown, slow;
    VideoTimes times = VideoLastTimes();
    game += game_ms;
    build += times.build;
    gpu += times.gpu;
    worst = game_ms + times.build > worst ? game_ms + times.build : worst;
    slow += frames > 1;
    shown++;
    if (++count < 60)
        return;
    int clock = RtClockFrames();
    printf("\x1b[H\n%s  %02d:%02d\x1b[K\n\nGame %5.2f ms  Build %5.2f ms\x1b[K\nGPU  %5.2f ms  Worst %5.2f ms\x1b[K\n"
           "Caught up %d of %d\x1b[K\n\nSELECT: other screen\nX: size\n",
           kPartNames[part], clock / 3600, clock / 60 % 60, game / count, build / count, gpu / count, worst, slow, shown);
    game = build = gpu = worst = 0;
    count = 0;
}

/* False to quit. */
static bool Play(int part) {
    const char *error = "";
    VideoSize size = VIDEO_EXACT;
    Pacer pacer = {0};
    printf("\x1b[2J\n%s\n", kPartNames[part]);
    if (!RtLoadPart(kParts[part], "en", &error)) {
        printf("\n%s\n\nSTART: back\n", error);
        while (aptMainLoop()) {
            hidScanInput();
            if (hidKeysDown() & KEY_START)
                return true;
            gspWaitForVBlank();
        }
        return false;
    }
    printf("\x1b[2J");
    while (aptMainLoop()) {
        C3D_FrameSync();
        hidScanInput();
        u32 keys = hidKeysDown();
        if (keys & KEY_SELECT) {
            g_picture_on = g_picture_on == VIDEO_TOP ? VIDEO_BOTTOM : VIDEO_TOP;
            SetScreens();
        }
        if (keys & KEY_X)
            size = (VideoSize)((size + 1) % VIDEO_SIZES);
        int frames = FramesDue(&pacer);
        u64 start = svcGetSystemTick();
        for (int i = 0; i < frames; i++)
            RtRunFrame(ReadPad());
        double game_ms = Seconds(svcGetSystemTick() - start) * 1000;
        if (frames)
            VideoShow(g_picture_on, size);
        Status(part, game_ms, frames);
        if (RtPartEnded())
            return part + 1 == PARTS || Play(part + 1);
    }
    return false;
}

int main(void) {
    gfxInitDefault();
    consoleDebugInit(debugDevice_SVC);
    RtSetDataDir(DATA_DIR);
    bool ready = VideoInit();
    SetScreens();
    if (!SoundInit())
        fprintf(stderr, "[sound] the DSP wouldn't start: no sound\n");
    if (!ready) {
        printf("The GPU wouldn't start.\n");
    } else {
        for (int part; (part = PickPart()) >= 0 && Play(part);)
            printf("\x1b[2J");
        SoundExit();
        VideoExit();
    }
    gfxExit();
    return 0;
}
