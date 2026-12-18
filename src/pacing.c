/* Pacing modes: how the broadcast clock treats the player.
 *
 * Real Time runs the clock without stopping, as in 1997: timed events and the
 * scene's deadline interrupt whatever the player was doing.
 *
 * Unlimited stops the clock one second before each timed event or deadline in a
 * scene where the player can act, until they choose to move on. Everything is
 * read from what the game itself armed when the scene started ($C0:8444), so no
 * part of this is specific to a scene. The clock still runs through cutscenes,
 * which stay in sync with their voices.
 *
 * In both, a player with nothing left to do can move on early: START in their turn
 * asks, and START again takes the clocks to one second before whatever is armed
 * next. The broadcast has only music in the player's turns, so no voice is lost.
 *
 * What this adds to the machine lives in WRAM so that save states and rewind
 * capture it. The rest is recomputed each frame.
 */
#include "pacing.h"

#include <stdio.h>

#include "bsx_wram.h"
#include "common_rtl.h"
#include "script.h"
#include "session.h"
#include "snes_osd.h"

enum {
    /* Each scene opens with events at +0s and +2s that start it. */
    LAST_OPENING_EVENT_SECOND = 2,
    /* The game's script variable for "a timed event is playing out". */
    EVENT_RUNNING = 0xFF,
    /* START and SELECT move on: the game only reads START on its waiting screens, and never
     * SELECT. High byte of the pad word. */
    PAD_HIGH_MOVE_ON = 0x10 | 0x20,
    PAD_MOVE_ON = PAD_HIGH_MOVE_ON << 8,
    HOLD_NOTICE_FRAMES = 60 * 20,
    HOLD_NOTICE_MS = 5000,
    /* How long the question about moving on early stays open, and how soon an answer counts: a
     * worn button's second contact isn't one. */
    ASK_FRAMES = 60 * 5,
    ASK_SETTLE_FRAMES = 20,
    ASK_WAS_DOWN = 0x8000,
    ASK_MS = 5000,
    SECONDS_PER_HOUR = 3600,
    MAX_SCENES = 32,
    MAX_STRETCHES = 128,
};

static PacingMode g_mode;
static bool g_holding;
static int g_notice_frames;
static int g_asking;  /* frames left to answer the question about moving on early */

void PacingSetMode(PacingMode mode) { g_mode = mode; }
PacingMode PacingGetMode(void) { return g_mode; }
bool PacingIsHolding(void) { return g_holding; }
bool PacingIsAsking(void) { return g_asking > 0; }

/* True if the scene defines any actions for the player. Depends only on the ROM. */
static bool SceneHasActions(int part, int scene) {
    static int8 parts[PART_COUNT][MAX_SCENES];  /* 0 unknown, 1 yes, -1 no */
    if (scene <= 0 || scene >= MAX_SCENES)
        return false;
    int8 *cache = parts[part];
    if (!cache[scene]) {
        cache[scene] = -1;
        ScriptItem item = {.next = ScriptScene(scene)};
        do {
            ScriptStep(item.next, &item);
            if (item.op == OP_LABEL)
                cache[scene] = 1;
        } while (item.op != OP_END);
    }
    return cache[scene] > 0;
}

static bool CurrentSceneHasActions(const uint8 *ram) {
    return SceneHasActions(ram[WRAM_PVS_PART], WramRead16(ram, WRAM_SCENE_NUMBER));
}

/* Which parts of a scene's script are scripted and which are the player's. The script is laid
 * out in stretches: the scene's opening starts at its event at +0s ($04), with the one at +2s
 * ($0F); each timed event ($04) and the deadline ($03) start one, and so does each action the
 * player can choose ($05). Only the actions are the player's. The game marks none of the rest
 * as an event: $40 is $FF only while the screen changes, and clear again before anyone speaks. */
typedef struct Stretch {
    uint32 from;
    bool scripted;
} Stretch;

typedef struct SceneLayout {
    bool known;
    int count;
    uint32 end;
    Stretch stretches[MAX_STRETCHES];
} SceneLayout;

static const SceneLayout *Layout(int part, int scene) {
    static SceneLayout parts[PART_COUNT][MAX_SCENES];
    SceneLayout *layout = &parts[part][scene];
    if (!layout->known) {
        layout->known = true;
        ScriptItem item = {.next = ScriptScene(scene)};
        do {
            ScriptStep(item.next, &item);
            bool scripted = item.op == OP_EVENT || item.op == OP_NEXT_EVENT || item.op == OP_DEADLINE;
            if ((scripted || item.op == OP_LABEL) && layout->count < MAX_STRETCHES)
                layout->stretches[layout->count++] = (Stretch){item.addr, scripted};
        } while (item.op != OP_END);
        layout->end = item.next;
    }
    return layout;
}

/* Whether the scene's window is running a scripted stretch of the scene. */
static bool RunningScript(const uint8 *ram) {
    int scene = WramRead16(ram, WRAM_SCENE_NUMBER);
    uint16 pc = WramRead16(ram, WRAM_SCENE_WINDOW + WINDOW_PC);
    if (scene <= 0 || scene >= MAX_SCENES || pc == 0xFFFF)
        return false;
    uint32 start = ScriptScene(scene), at = (uint32)ram[WRAM_SCENE_WINDOW + WINDOW_BANK] << 16 | pc;
    uint16 back = WramRead16(ram, WRAM_SCENE_WINDOW + WINDOW_RETURN_PC);
    if (back != 0xFFFF)
        at = (start & 0xFF0000) | back;  /* in a speaker's name, which is in WRAM */
    const SceneLayout *layout = Layout(ram[WRAM_PVS_PART], scene);
    if (at >= layout->end)
        return false;
    bool scripted = false;  /* before the first stretch: not this scene's */
    for (int i = 0; i < layout->count && layout->stretches[i].from <= at; i++)
        scripted = layout->stretches[i].scripted;
    return scripted;
}

bool PacingPlayersTurn(const uint8 *ram) {
    return CurrentSceneHasActions(ram) && ram[WRAM_VAR_EVENT_STATE] != EVENT_RUNNING && !RunningScript(ram);
}

/* The soonest second, on the scene counter, at which anything is armed to happen.
 * -1 if nothing is. */
static int NextTimedSecond(const uint8 *ram) {
    int next = -1;
    for (int i = 0; i < EVENT_SLOT_COUNT; i++) {
        if (WramRead16(ram, WRAM_SLOT_SCRIPT + i * 2) == 0xFFFF)
            continue;
        int when = WramRead16(ram, WRAM_SLOT_TIME + i * 2);
        if (next < 0 || when < next)
            next = when;
    }
    if (WramRead16(ram, WRAM_DEADLINE_SCRIPT) != 0xFFFF) {
        int when = WramRead16(ram, WRAM_DEADLINE_TIME);
        if (next < 0 || when < next)
            next = when;
    }
    return next;
}

/* Both clocks on by this many seconds, or back. An event's scene can run past the next event's
 * time: taking them back lets the player still act before it fires. */
static void MoveClocks(uint8 *ram, int seconds) {
    int scene = (int16)WramRead16(ram, WRAM_SCENE_SECONDS) + seconds;
    ram[WRAM_SCENE_SECONDS] = (uint8)scene;
    ram[WRAM_SCENE_SECONDS + 1] = (uint8)(scene >> 8);
    int total = ram[WRAM_MINUTE] * 60 + ram[WRAM_SECOND] + seconds;
    if (total >= 0 && total < SECONDS_PER_HOUR) {
        ram[WRAM_MINUTE] = (uint8)(total / 60);
        ram[WRAM_SECOND] = (uint8)(total % 60);
    }
}

/* The player has moved on from what's armed at this second of the scene: don't hold for it. */
static void Release(uint8 *ram, int scene, int next) {
    ram[WRAM_PVS_RELEASED_SCENE] = (uint8)scene;
    ram[WRAM_PVS_RELEASED_SCENE + 1] = (uint8)(scene >> 8);
    ram[WRAM_PVS_RELEASED_SECOND] = (uint8)next;
    ram[WRAM_PVS_RELEASED_SECOND + 1] = (uint8)(next >> 8);
}

static void Log(const uint8 *ram, const char *what, int next) {
    fprintf(stderr, "[pacing] %s: clock %02d:%02d scene %d +%ds, next at +%ds\n", what,
            ram[WRAM_MINUTE], ram[WRAM_SECOND], WramRead16(ram, WRAM_SCENE_NUMBER),
            (int16)WramRead16(ram, WRAM_SCENE_SECONDS), next);
}

static bool ShouldHold(uint8 *ram) {
    if (g_mode != PACING_UNLIMITED)
        return false;
    int scene = WramRead16(ram, WRAM_SCENE_NUMBER);
    if (!CurrentSceneHasActions(ram))
        return false;
    int next = NextTimedSecond(ram);
    if (next <= LAST_OPENING_EVENT_SECOND)
        return false;
    int now = (int16)WramRead16(ram, WRAM_SCENE_SECONDS);
    if (now < next - 1 || ram[WRAM_VAR_EVENT_STATE] == EVENT_RUNNING)
        return false;
    if (WramRead16(ram, WRAM_PVS_RELEASED_SCENE) == scene &&
        WramRead16(ram, WRAM_PVS_RELEASED_SECOND) == next)
        return false;
    if (ram[WRAM_PAD1_PRESSED + 1] & PAD_HIGH_MOVE_ON) {
        Release(ram, scene, next);
        Log(ram, "moved on", next);
        snes_osd_push("Moving on", 0);
        return false;
    }
    if (now >= next)
        MoveClocks(ram, next - 1 - now);
    if (!g_holding) {
        Log(ram, "holding", next);
        g_notice_frames = 0;
    }
    return true;
}

/* The second of the scene the player could move on to now: what's armed next, if it's their turn
 * and that's more than a second off and within the hour. -1 if there's nothing to skip. */
static int EarlyTarget(const uint8 *ram) {
    if (!PacingPlayersTurn(ram))
        return -1;
    const int next = NextTimedSecond(ram), now = (int16)WramRead16(ram, WRAM_SCENE_SECONDS);
    if (next < 0 || now >= next - 1)
        return -1;
    if (ram[WRAM_MINUTE] * 60 + ram[WRAM_SECOND] + next - 1 - now >= SECONDS_PER_HOUR)
        return -1;
    return next;
}

/* START in the player's turn asks whether to move on; START again does. Any other button, or
 * the turn ending, takes the question away. */
static void MoveOnEarly(uint8 *ram) {
    const uint16 kept = WramRead16(ram, WRAM_PVS_ASKING), pressed = WramRead16(ram, WRAM_PAD1_PRESSED);
    const bool down = (pressed & PAD_MOVE_ON) != 0, press = down && !(kept & ASK_WAS_DOWN);
    const int next = EarlyTarget(ram);
    int asking = kept & ~ASK_WAS_DOWN;
    if (next < 0 || (pressed & ~PAD_MOVE_ON)) {
        asking = 0;
    } else if (!press) {
        asking -= asking > 0;
    } else if (!asking) {
        asking = ASK_FRAMES;
        snes_osd_push("Move on to the next scene? START again: yes", ASK_MS);
    } else if (asking <= ASK_FRAMES - ASK_SETTLE_FRAMES) {
        asking = 0;
        MoveClocks(ram, next - 1 - (int16)WramRead16(ram, WRAM_SCENE_SECONDS));
        Release(ram, WramRead16(ram, WRAM_SCENE_NUMBER), next);
        Log(ram, "moved on early", next);
        snes_osd_push("Moving on", 0);
    }
    ram[WRAM_PVS_ASKING] = (uint8)asking;
    ram[WRAM_PVS_ASKING + 1] = (uint8)(asking >> 8 | (down ? ASK_WAS_DOWN >> 8 : 0));
    g_asking = asking;
}

bool PacingOnFrame(uint8 *ram) {
    MoveOnEarly(ram);
    g_holding = ShouldHold(ram);
    if (g_holding && g_notice_frames-- <= 0) {
        snes_osd_push("Time stopped. START: move on", HOLD_NOTICE_MS);
        g_notice_frames = HOLD_NOTICE_FRAMES;
    }
    return g_holding;
}
