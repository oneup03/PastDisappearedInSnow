/* BS Tantei Club: Yuki ni Kieta Kako on the 3DS. The game is the player's own, as the PC version
 * exports it, read from the SD card: the program holds none of it. */
#include <3ds.h>
#include <citro3d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "audio_stream.h"
#include "pacing.h"
#include "rt.h"
#include "rt_game.h"
#include "saves.h"
#include "sound.h"
#include "text.h"
#include "title.h"
#include "touch.h"
#include "ui.h"
#include "video.h"

#define DATA_DIR "sdmc:/3ds/PastVanishedSnow"

/* The main thread's stack for a .3dsx; the CIA's is StackSize in its RSF. */
u32 __stacksize__ = 512 * 1024;

enum {
    AUTOSAVE_FRAMES = 60 * 120,  /* so that a flat battery costs two minutes at most */
    TOAST_FRAMES = 60 * 5,
    CIRCLE_DEAD = 45,            /* of about 155 */
};

static const char *const kParts[UI_PARTS] = {"zen", "chu", "kou"};

static bool g_playing;   /* a part is loaded and going; otherwise it's the title */
static bool g_menu;      /* a menu is open over it */
static uint8 *g_title;   /* the title as a picture, in the language */
static int g_toast;      /* frames left of the notice that time is waiting */
static bool g_waiting;
static bool g_loaded;    /* something has been, since the last frame: not one to time */
static UiButton g_pressed;

/* ---- log.txt -------------------------------------------------------------------------------- */

/* How starting went, written a step at a time so that the last line says where it stopped. */
static char g_steps[1024];

static void LogStep(const char *what) {
    const size_t length = strlen(g_steps);
    snprintf(g_steps + length, sizeof(g_steps) - length, "%6lu ms  %s\n",
             (unsigned long)(svcGetSystemTick() * 1000 / SYSCLOCK_ARM11 % 1000000), what);
    FILE *f = fopen(DATA_DIR "/log.txt", length ? "a" : "w");
    if (!f)
        return;
    if (!length)
        fprintf(f, "Built %s\n", __DATE__ " " __TIME__);
    fputs(g_steps + length, f);
    fclose(f);
}

/* How it has gone, written as the player leaves: for working out what a console made of it. */
static struct {
    int frames, late;        /* late: over a refresh's 16.7 ms */
    double total, worst;     /* ms, the GPU's own work aside */
    int worst_part, worst_clock;
    char machine[64];
} g_log;

static void LogFrame(u64 ticks) {
    const double ms = (double)ticks * 1000 / SYSCLOCK_ARM11;
    g_log.frames++;
    g_log.total += ms;
    g_log.late += ms > 16.7;
    if (ms > g_log.worst) {
        g_log.worst = ms;
        g_log.worst_part = RtPart();
        g_log.worst_clock = RtClockFrames() / 60;
    }
}

static void LogMachine(void) {
    u8 model = 0;
    bool is_new = false;
    if (R_SUCCEEDED(cfguInit())) {
        CFGU_GetSystemModel(&model);
        cfguExit();
    }
    APT_CheckNew3DS(&is_new);
    snprintf(g_log.machine, sizeof(g_log.machine), "model %d%s, memory for us %lu KB + %lu KB", model, is_new ? " (New)" : "",
             (unsigned long)(envGetHeapSize() / 1024), (unsigned long)(envGetLinearHeapSize() / 1024));
}

static void LogWrite(void) {
    FILE *f = g_log.frames ? fopen(DATA_DIR "/log.txt", "w") : NULL;
    if (!f)
        return;
    fprintf(f, "Built %s\n%s%s\nSmallest linear memory left %lu KB\n%d pictures, %.2f ms on average, %d over 16.7 ms\n"
               "Slowest %.1f ms, part %d at %02d:%02d\nGaps in the sound: %d\n",
            __DATE__ " " __TIME__, g_steps, g_log.machine, (unsigned long)(linearSpaceFree() / 1024), g_log.frames,
            g_log.total / g_log.frames, g_log.late, g_log.worst, g_log.worst_part + 1, g_log.worst_clock / 60 % 60,
            g_log.worst_clock % 60, AudioStreamGaps());
    fclose(f);
}

/* ---- what's on the screens -------------------------------------------------------------- */

static VideoScreen PictureScreen(void) {
    return !g_playing ? VIDEO_NEITHER : g_ui.settings.picture_on_top ? VIDEO_TOP : VIDEO_BOTTOM;
}

static VideoSize PictureSize(void) { return (VideoSize)g_ui.settings.size; }

/* Beside the picture there's room for buttons, unless it's as tall as the screen. */
static bool HaveStrips(void) { return g_ui.settings.picture_on_top || PictureSize() == VIDEO_EXACT; }

static void DrawScreens(void) {
    Canvas *top = VideoCanvas(VIDEO_TOP), *touch = VideoCanvas(VIDEO_BOTTOM);
    const VideoScreen picture = PictureScreen();
    if (g_menu)
        UiDrawMenu(touch);
    else
        UiDrawTouchScreen(touch, picture == VIDEO_BOTTOM, HaveStrips(), g_waiting, g_pressed);
    if (picture == VIDEO_TOP)
        CanvasFill(top, 0, 0, top->width, top->height, 0);
    else
        UiDrawTopScreen(top, g_title, g_playing ? RtPart() : -1);
    if (g_toast && !g_menu && picture != VIDEO_NEITHER)
        UiDrawToast(VideoCanvas(picture), UI_HOLDING);
    VideoCanvasChanged(VIDEO_TOP);
    VideoCanvasChanged(VIDEO_BOTTOM);
}

/* Before something that takes a moment. */
static void ShowLoading(void) {
    g_loaded = true;
    UiDrawNotice(VideoCanvas(VIDEO_BOTTOM), UI_LOADING);
    VideoCanvasChanged(VIDEO_BOTTOM);
    VideoShow(PictureScreen(), PictureSize(), false);
    C3D_FrameSync();
}

static void UseLanguage(void) {
    const char *key = UiLanguageKey(g_ui.settings.language);
    RtGameSetLanguage(key);
    TextSetLanguage(key);
    TextLoadFonts();
    if (!g_title)
        g_title = (uint8 *)malloc(256 * 224 * 4);
    if (g_title)
        TitleDrawScreen(g_title);
}

/* ---- starting and stopping --------------------------------------------------------------- */

static u64 g_pace_start;
static u32 g_pace_frames;

static void Pause(bool paused) {
    AudioStreamPause(paused);
    SoundPause(paused);
    g_pace_start = 0;  /* the time that went by doesn't count */
}

static void OpenTitle(UiString news) {
    g_playing = false;
    g_menu = true;
    g_waiting = false;
    g_toast = 0;
    Pause(true);
    UiOpenTitle();
    if (news != UI_STRINGS)
        UiSay(news);
    DrawScreens();
}

static void CloseMenu(void) {
    g_menu = false;
    Pause(false);
    DrawScreens();
}

/* A part from its start, or from a state. Back to the title if that can't be done. */
static bool Begin(int part, const void *state, size_t size) {
    const char *error = "";
    ShowLoading();
    Pause(true);
    bool good = RtLoadPart(kParts[part], UiLanguageKey(g_ui.settings.language), &error) && (!state || RtLoadState(state, size));
    if (!good) {
        fprintf(stderr, "[main] %s: %s\n", kParts[part], error);
        OpenTitle(UI_NOT_LOADED);
        return false;
    }
    g_playing = true;
    g_waiting = false;
    g_toast = 0;
    CloseMenu();
    return true;
}

static void BeginPlace(int place) {
    const void *state;
    size_t size;
    if (PlaceRead(place, &state, &size))
        Begin(RtStatePart(state, size), state, size);
    else
        UiSay(UI_NOT_LOADED);
}

static void KeepPlace(void) {
    if (!g_playing)
        return;
    PlaceSave(PLACE_RESUME);
    ScoreSave();
    LogWrite();
}

/* The game's text follows the language from where it is. */
static void ChangeLanguage(void) {
    void *state = g_playing ? malloc(RtStateSize()) : NULL;
    ShowLoading();
    UseLanguage();
    if (g_playing && state) {
        const char *error = "";
        const int part = RtPart();
        RtSaveState(state);
        if (!RtLoadPart(kParts[part], UiLanguageKey(g_ui.settings.language), &error) || !RtLoadState(state, RtStateSize()))
            OpenTitle(UI_NOT_LOADED);
    }
    free(state);
}

static void PartEnded(void) {
    const int next = RtPart() + 1;
    ScoreSave();
    if (next < UI_PARTS && g_ui.parts[next]) {
        Begin(next, NULL, 0);
        return;
    }
    PlaceForget(PLACE_RESUME);
    OpenTitle(UI_STRINGS);
}

/* The HOME Menu, the lid, or the power button: there may be no coming back. */
static void OnApt(APT_HookType hook, void *unused) {
    (void)unused;
    if (hook == APTHOOK_ONSUSPEND || hook == APTHOOK_ONSLEEP) {
        AudioStreamPause(true);
        KeepPlace();
    } else if ((hook == APTHOOK_ONRESTORE || hook == APTHOOK_ONWAKEUP) && !g_menu) {
        Pause(false);
    }
}

/* ---- in a menu ------------------------------------------------------------------------------ */

static bool g_quit;

static void MenuFrame(void) {
    static bool touched;
    const u32 down = hidKeysDown(), repeat = hidKeysDownRepeat();
    touchPosition touch;
    hidTouchRead(&touch);
    const bool touching = hidKeysHeld() & KEY_TOUCH;
    const UiInput input = {
        .up = repeat & KEY_UP, .down = repeat & KEY_DOWN, .left = down & KEY_LEFT, .right = down & KEY_RIGHT,
        .ok = down & (KEY_A | KEY_START), .back = down & (KEY_B | KEY_X | KEY_Y),
        .tapped = touching && !touched, .x = touch.px, .y = touch.py,
    };
    touched = touching;
    int number = 0;
    if (!input.up && !input.down && !input.left && !input.right && !input.ok && !input.back && !input.tapped)
        return;
    switch (UiStep(&input, &number)) {
    case UI_DO_CONTINUE: BeginPlace(PLACE_RESUME); break;
    case UI_DO_START: Begin(number, NULL, 0); break;
    case UI_DO_LOAD: BeginPlace(PLACE_SLOT + number); break;
    case UI_DO_SAVE: UiSay(PlaceSave(PLACE_SLOT + number) ? UI_SAVED : UI_NOT_SAVED); break;
    case UI_DO_RETURN: CloseMenu(); break;
    case UI_DO_LEAVE:
        KeepPlace();
        OpenTitle(UI_STRINGS);
        break;
    case UI_DO_LANGUAGE:
        ChangeLanguage();
        SettingsSave();
        break;
    case UI_DO_SETTINGS:
        PacingSetMode(g_ui.settings.unlimited ? PACING_UNLIMITED : PACING_REAL_TIME);
        SettingsSave();
        break;
    case UI_DO_QUIT: g_quit = true; break;
    default: break;
    }
    DrawScreens();
}

/* ---- in the game ---------------------------------------------------------------------------------- */

/* How many frames to run before the next refresh, to keep time. The screen refreshes 59.83 times
 * a second and the game's clock runs at 60.10, so it's one, and now and then two. */
static int FramesDue(void) {
    static const double kRate = 60.0988;
    enum { LOST = 15 };  /* this far behind, something else had the console: don't catch up */
    const u64 now = svcGetSystemTick();
    double behind = g_pace_start ? (double)(now - g_pace_start) / SYSCLOCK_ARM11 * kRate - g_pace_frames : LOST;
    if (behind >= LOST || behind < -LOST) {
        g_pace_start = now;
        g_pace_frames = 0;
        behind = 1;
    }
    int due = behind >= 2.5 ? 3 : behind >= 1.5 ? 2 : behind > -0.5 ? 1 : 0;
    g_pace_frames += (u32)due;
    return due;
}

/* What's held from before the game had the buttons, such as the A that closed a menu: not its. */
static u32 g_not_its;
static bool g_touch_not_its = true;

static u16 ReadPad(void) {
    static const struct {
        u32 key;
        u16 button;
    } kButtons[] = {
        {KEY_B, 0x8000},    {KEY_START, 0x1000}, {KEY_UP, 0x0800}, {KEY_DOWN, 0x0400},
        {KEY_LEFT, 0x0200}, {KEY_RIGHT, 0x0100}, {KEY_A, 0x0080},  {KEY_L, 0x0020},
        {KEY_R, 0x0010},
    };
    g_not_its &= hidKeysHeld();
    const u32 held = hidKeysHeld() & ~g_not_its;  /* (the directions are the Circle Pad's too) */
    u16 pad = 0;
    for (size_t i = 0; i < sizeof(kButtons) / sizeof(kButtons[0]); i++) {
        if (held & kButtons[i].key)
            pad |= kButtons[i].button;
    }
    return pad;
}

/* The stylus, on the picture or on a button beside it: whichever it went down on keeps it. */
static void ReadTouch(u16 *pad) {
    static bool on_picture;
    static UiButton button;
    static bool touched;
    const bool touching = hidKeysHeld() & KEY_TOUCH;
    touchPosition at;
    hidTouchRead(&at);
    if (!touching)
        g_touch_not_its = false;
    const bool ours = touching && !g_touch_not_its;
    const VideoRect r = VideoPictureRect(VIDEO_BOTTOM, g_ui.settings.picture_on_top ? VIDEO_EXACT : PictureSize());
    if (ours && !touched) {
        button = HaveStrips() ? UiButtonAt(at.px, at.py) : UI_NO_BUTTON;
        on_picture = button == UI_NO_BUTTON;
    }
    touched = ours;
    TouchSet(ours && on_picture, (at.px - r.left) * 256 / r.width, (at.py - r.top) * 224 / r.height);
    const UiButton now = ours ? button : UI_NO_BUTTON;
    *pad |= now == UI_BUTTON_B ? 0x8000 : now == UI_BUTTON_START ? 0x1000 : 0;
    if (now == g_pressed)
        return;
    g_pressed = now;
    if (now == UI_BUTTON_SCREEN) {
        g_ui.settings.picture_on_top = !g_ui.settings.picture_on_top;
        SettingsSave();
    }
    g_menu = now == UI_BUTTON_MENU;  /* opened by the caller */
    DrawScreens();
}

static void OpenMenu(void) {
    g_menu = true;
    g_pressed = UI_NO_BUTTON;
    Pause(true);
    UiOpenGameMenu();
    DrawScreens();
}

static void GameFrame(void) {
    static int since_saved;
    const u32 down = hidKeysDown();
    if (down & KEY_SELECT) {
        g_ui.settings.picture_on_top = !g_ui.settings.picture_on_top;
        SettingsSave();
        DrawScreens();
    }
    u16 pad = ReadPad();
    ReadTouch(&pad);
    if (g_menu || (down & (KEY_X | KEY_Y))) {
        OpenMenu();
        return;
    }
    const int frames = FramesDue();
    for (int i = 0; i < frames; i++)
        RtRunFrame(pad);
    if (RtPartEnded()) {
        PartEnded();
        return;
    }
    if (PacingIsHolding() != g_waiting) {
        g_waiting = !g_waiting;
        g_toast = g_waiting ? TOAST_FRAMES : 0;
        DrawScreens();
    } else if (g_toast && --g_toast == 0) {
        DrawScreens();
    }
    if (++since_saved >= AUTOSAVE_FRAMES) {
        since_saved = 0;
        PlaceSaveLater(PLACE_RESUME);
    }
}

/* ---- all of it ---------------------------------------------------------------------------------------- */

static void FindParts(void) {
    for (int i = 0; i < UI_PARTS; i++) {
        char path[96];
        struct stat info;
        snprintf(path, sizeof(path), "%s/images/%s.sfc", DATA_DIR, kParts[i]);
        g_ui.parts[i] = stat(path, &info) == 0 && info.st_size == RT_ROM_SIZE;
    }
}

/* When there's no drawing anything: libctru's own text, which the CPU writes to the screen. */
static int CannotDraw(const char *why) {
    LogStep(why);
    consoleInit(GFX_BOTTOM, NULL);
    printf("\n Past Vanished Snow can't start:\n\n %s.\n\n"
           " There's a log.txt on the SD card, in\n 3ds/PastVanishedSnow.\n\n Press START to leave.\n", why);
    while (aptMainLoop()) {
        hidScanInput();
        if (hidKeysDown() & KEY_START)
            break;
        gspWaitForVBlank();
    }
    gfxExit();
    return 1;
}

int main(void) {
    aptHookCookie hook;
    gfxInitDefault();
    consoleDebugInit(debugDevice_SVC);
    LogStep("starting");
    RtSetDataDir(DATA_DIR);
    if (!VideoInit())
        return CannotDraw("There isn't enough memory for the picture");
    LogStep("picture ready");
    VideoShow(VIDEO_NEITHER, VIDEO_EXACT, false);
    if (!VideoAnswers())
        return CannotDraw("The GPU has stopped");
    LogStep("picture drawn");
    LogMachine();
    SavesInit(DATA_DIR);
    FindParts();
    LogStep("saves and images looked for");
    UseLanguage();
    LogStep("fonts read");
    PacingSetMode(g_ui.settings.unlimited ? PACING_UNLIMITED : PACING_REAL_TIME);
    hidSetRepeatParameters(20, 6);
    ShowLoading();  /* (before the sound: the DSP is the one thing that could keep it waiting) */
    LogStep("starting the sound");
    LogStep(SoundInit() ? "sound ready" : "no sound: the DSP wouldn't start");
    aptHook(&hook, OnApt, NULL);
    OpenTitle(UI_STRINGS);
    LogStep("title open");
    while (!g_quit && aptMainLoop()) {
        C3D_FrameSync();
        hidScanInput();
        const u64 start = svcGetSystemTick();
        const bool was_menu = g_menu, was_playing = g_playing;
        if (g_menu) {
            MenuFrame();
            g_not_its = hidKeysHeld();
            g_touch_not_its = true;
        } else {
            GameFrame();
        }
        const bool ran = !was_menu && was_playing && g_playing && !g_menu;
        VideoShow(PictureScreen(), PictureSize(), ran);
        if (ran && !g_loaded)
            LogFrame(svcGetSystemTick() - start);
        g_loaded = false;
    }
    KeepPlace();
    aptUnhook(&hook);
    SoundExit();
    SavesExit();
    VideoExit();
    gfxExit();
    return 0;
}
