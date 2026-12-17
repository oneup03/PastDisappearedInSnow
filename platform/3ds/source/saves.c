#include "saves.h"

#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "rt.h"
#include "video.h"

/* A place is this, then the runtime's state. */
typedef struct PlaceHeader {
    char magic[4];  /* "PVSP" */
    uint32 format, part, clock, size, check;
} PlaceHeader;

enum {
    PLACE_FORMAT = 1,
    PIECE = 16 * 1024,  /* written at a time, so that the sound's reads get their turn */
    THREAD_STACK = 16 * 1024,
};

static char g_dir[200];
static uint8 *g_state;     /* a header and a state: for whichever is being read or written */
static size_t g_state_size;
static Thread g_writer;
static LightEvent g_write_asked, g_write_done;
static bool g_writing, g_stop;
static char g_write_path[256];

static uint32 Check(const uint8 *bytes, size_t size) {
    uint32 hash = 2166136261u;
    for (size_t i = 0; i + 4 <= size; i += 4) {
        uint32 word;
        memcpy(&word, bytes + i, 4);
        hash = (hash ^ word) * 16777619u;
    }
    return hash;
}

static void PlacePath(int place, char *path, size_t size) {
    if (place == PLACE_RESUME)
        snprintf(path, size, "%s/resume.sav", g_dir);
    else
        snprintf(path, size, "%s/slot%d.sav", g_dir, place - PLACE_SLOT + 1);
}

/* Under another name first, so that a write that's cut short can't spoil what was there. */
static bool WriteFile(const char *path, const void *bytes, size_t size, bool gently) {
    char temporary[270];
    snprintf(temporary, sizeof(temporary), "%s.new", path);
    FILE *f = fopen(temporary, "wb");
    if (!f)
        return false;
    setvbuf(f, NULL, _IONBF, 0);
    bool good = true;
    for (size_t at = 0; at < size && good; at += PIECE) {
        size_t count = size - at < PIECE ? size - at : PIECE;
        good = fwrite((const uint8 *)bytes + at, 1, count, f) == count;
        if (gently)
            svcSleepThread(2000000);
    }
    good = fclose(f) == 0 && good;
    if (!good) {
        remove(temporary);
        return false;
    }
    remove(path);  /* (the SD card won't rename over a file) */
    return rename(temporary, path) == 0;
}

/* What was written last, if it was cut off between the two names. */
static FILE *OpenSaved(const char *path) {
    char temporary[270];
    FILE *f = fopen(path, "rb");
    snprintf(temporary, sizeof(temporary), "%s.new", path);
    if (!f && rename(temporary, path) == 0)
        f = fopen(path, "rb");
    return f;
}

static bool HeaderGood(const PlaceHeader *h) {
    return memcmp(h->magic, "PVSP", 4) == 0 && h->format == PLACE_FORMAT && h->part < UI_PARTS && h->size == RtStateSize();
}

static UiPlace *Shown(int place) { return place == PLACE_RESUME ? &g_ui.resume : &g_ui.slots[place - PLACE_SLOT]; }

static void Show(int place, const PlaceHeader *h) {
    *Shown(place) = (UiPlace){h != NULL, h ? (int)h->part : 0, h ? (int)h->clock : 0};
}

/* ---- places ---------------------------------------------------------------------------- */

static void WaitForWriter(void) {
    if (g_writing)
        LightEvent_Wait(&g_write_done);
    g_writing = false;
}

static void Gather(int place) {
    PlaceHeader h = {{'P', 'V', 'S', 'P'}, PLACE_FORMAT, (uint32)RtPart(), (uint32)RtClockFrames() / 60, (uint32)RtStateSize(), 0};
    RtSaveState(g_state + sizeof(h));
    h.check = Check(g_state + sizeof(h), h.size);
    memcpy(g_state, &h, sizeof(h));
    Show(place, &h);
}

bool PlaceSave(int place) {
    char path[256];
    if (!g_state || RtPart() < 0)
        return false;
    WaitForWriter();
    const UiPlace was = *Shown(place);
    PlacePath(place, path, sizeof(path));
    Gather(place);
    bool good = WriteFile(path, g_state, g_state_size, false);
    if (!good)
        *Shown(place) = was;
    return good;
}

void PlaceSaveLater(int place) {
    if (!g_state || !g_writer || RtPart() < 0)
        return;
    if (g_writing && !LightEvent_TryWait(&g_write_done))
        return;
    g_writing = true;
    Gather(place);
    PlacePath(place, g_write_path, sizeof(g_write_path));
    LightEvent_Signal(&g_write_asked);
}

static void WriterMain(void *unused) {
    (void)unused;
    for (;;) {
        LightEvent_Wait(&g_write_asked);
        if (g_stop)
            return;
        if (!WriteFile(g_write_path, g_state, g_state_size, true))
            fprintf(stderr, "[saves] couldn't write %s\n", g_write_path);
        LightEvent_Signal(&g_write_done);
    }
}

bool PlaceRead(int place, const void **state, size_t *size) {
    char path[256];
    PlaceHeader h;
    if (!g_state)
        return false;
    WaitForWriter();
    PlacePath(place, path, sizeof(path));
    FILE *f = OpenSaved(path);
    if (!f)
        return false;
    bool good = fread(g_state, 1, g_state_size, f) == g_state_size;
    fclose(f);
    memcpy(&h, g_state, sizeof(h));
    if (!good || !HeaderGood(&h) || h.check != Check(g_state + sizeof(h), h.size))
        return false;
    *state = g_state + sizeof(h);
    *size = h.size;
    return true;
}

void PlaceForget(int place) {
    char path[256];
    WaitForWriter();
    PlacePath(place, path, sizeof(path));
    remove(path);
    Show(place, NULL);
}

/* ---- the score ---------------------------------------------------------------------------- */

static uint32 g_score_on_card;  /* Check of what's in the file */

void ScoreSave(void) {
    char path[256];
    const uint32 now = Check(RtSaveMemory(), RT_SRAM_SIZE);
    if (now == g_score_on_card)
        return;
    snprintf(path, sizeof(path), "%s/save.srm", g_dir);
    if (WriteFile(path, RtSaveMemory(), RT_SRAM_SIZE, false))
        g_score_on_card = now;
    else
        fprintf(stderr, "[saves] couldn't write the score\n");
}

/* ---- settings ------------------------------------------------------------------------------- */

void SettingsSave(void) {
    const UiSettings *s = &g_ui.settings;
    char path[256], text[256];
    snprintf(path, sizeof(path), "%s/settings.txt", g_dir);
    int length = snprintf(text, sizeof(text), "language = %s\nunlimited = %d\npicture_on_top = %d\nsize = %d\n",
                          UiLanguageKey(s->language), s->unlimited, s->picture_on_top, s->size);
    if (!WriteFile(path, text, (size_t)length, false))
        fprintf(stderr, "[saves] couldn't write the settings\n");
}

static UiLanguage ConsoleLanguage(void) {
    u8 language = CFG_LANGUAGE_EN;
    if (R_SUCCEEDED(cfguInit())) {
        CFGU_GetSystemLanguage(&language);
        cfguExit();
    }
    return language == CFG_LANGUAGE_JP ? UI_JAPANESE
           : language == CFG_LANGUAGE_ZH || language == CFG_LANGUAGE_TW ? UI_CHINESE : UI_ENGLISH;
}

static void SettingsLoad(void) {
    UiSettings *s = &g_ui.settings;
    char path[256], line[128], key[32], value[32];
    *s = (UiSettings){.language = ConsoleLanguage(), .size = VIDEO_FIT};
    snprintf(path, sizeof(path), "%s/settings.txt", g_dir);
    FILE *f = OpenSaved(path);
    while (f && fgets(line, sizeof(line), f)) {
        if (sscanf(line, "%31s = %31s", key, value) != 2)
            continue;
        if (strcmp(key, "language") == 0) {
            for (int i = 0; i < UI_LANGUAGES; i++)
                s->language = strcmp(value, UiLanguageKey((UiLanguage)i)) == 0 ? (UiLanguage)i : s->language;
        } else if (strcmp(key, "unlimited") == 0) {
            s->unlimited = atoi(value) != 0;
        } else if (strcmp(key, "picture_on_top") == 0) {
            s->picture_on_top = atoi(value) != 0;
        } else if (strcmp(key, "size") == 0) {
            s->size = abs(atoi(value)) % 3;
        }
    }
    if (f)
        fclose(f);
}

/* ---- all of it -------------------------------------------------------------------------------- */

void SavesInit(const char *data_dir) {
    char path[256];
    snprintf(g_dir, sizeof(g_dir), "%s/saves", data_dir);
    mkdir(g_dir, 0777);
    SettingsLoad();
    g_state_size = sizeof(PlaceHeader) + RtStateSize();
    g_state = (uint8 *)malloc(g_state_size);
    for (int place = PLACE_RESUME; place < PLACE_SLOT + UI_SLOTS; place++) {
        PlaceHeader h;
        PlacePath(place, path, sizeof(path));
        FILE *f = OpenSaved(path);
        Show(place, f && fread(&h, 1, sizeof(h), f) == sizeof(h) && HeaderGood(&h) ? &h : NULL);
        if (f)
            fclose(f);
    }
    snprintf(path, sizeof(path), "%s/save.srm", g_dir);
    FILE *f = OpenSaved(path);
    if (f) {
        if (fread(RtSaveMemory(), 1, RT_SRAM_SIZE, f) != RT_SRAM_SIZE)
            memset(RtSaveMemory(), 0, RT_SRAM_SIZE);
        fclose(f);
    }
    g_score_on_card = Check(RtSaveMemory(), RT_SRAM_SIZE);
    LightEvent_Init(&g_write_asked, RESET_ONESHOT);
    LightEvent_Init(&g_write_done, RESET_ONESHOT);
    s32 priority = 0x30;
    svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
    g_writer = threadCreate(WriterMain, NULL, THREAD_STACK, priority + 1, -2, false);
}

void SavesExit(void) {
    WaitForWriter();
    if (g_writer) {
        g_stop = true;
        LightEvent_Signal(&g_write_asked);
        threadJoin(g_writer, U64_MAX);
        threadFree(g_writer);
        g_writer = NULL;
    }
    free(g_state);
    g_state = NULL;
}
