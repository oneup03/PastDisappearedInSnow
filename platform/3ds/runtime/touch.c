/* The stylus, in place of src/mouse.c.
 *
 * The game has real SNES Mouse code: A and B on the buttons, and two objects that ask each frame how
 * far the mouse has moved, through $C0:D279 (X) and $C0:D289 (Y). One is the hand, which adds it to
 * its place. The other is a list of choices, where a move of 3 or more is one step: choice 0 and 1
 * down the left, 2 and 3 down the right.
 *
 * So the stylus moves the hand along under it, and picks out the choice it's on. Where a tap is to
 * press A as well, that goes in once, when the hand or the choice has got there, however long the
 * stylus then stays: the next press is the next tap's. When neither is on the screen there's only
 * text to move along, and a tap is just A. The D-pad takes the hand back. */
#include "touch.h"

#include "bsx_wram.h"
#include "cpu_state.h"
#include "mouse.h"
#include "session.h"

enum {
    PAD_A = 0x0080,
    PAD_DIRECTIONS = 0x0F00,
    /* The hand's place, in the object the game keeps at direct page $0C. */
    OBJECT_POINTER_REG = 0x0C, OBJECT_X = 0x1E, OBJECT_Y = 0x20,
    HAND_LEFT = 16, HAND_RIGHT = 238, HAND_TOP = 16, HAND_BOTTOM = 143,  /* as far as the game lets it go */
    /* The choices: which one is picked out, how many there are, and where they are on the picture. */
    WRAM_CHOICE = 0x434F, WRAM_CHOICES = 0x4453,
    CHOICE_TOP = 171, CHOICE_MIDDLE = 189, CHOICE_BOTTOM = 212, CHOICE_COLUMN = 126,
    STEP = 4,
    SETTLE_FRAMES = 2,   /* for the hand to get there, and for whatever's on screen to have asked */
    PRESS_FRAMES = 3,    /* that a tap holds A for */
    GIVE_UP_FRAMES = 30,
};

/* Where each part's reads for the hand return to; the others are the choices'. As in src/mouse.c. */
static const uint16 kHandX[PART_COUNT] = {0x7862, 0x7722, 0x78D5};
static const uint16 kHandY[PART_COUNT] = {0x7889, 0x7749, 0x78FC};

static bool g_down, g_was_down, g_presses;
static int g_x, g_y;
static bool g_in_control;        /* the hand follows the stylus, until the D-pad is used */
static bool g_waiting;           /* a tap that isn't where it's going, or whose A hasn't gone in yet */
static int g_tap_x, g_tap_y, g_age;
static int g_press_left;
static bool g_held;
static int g_choice_asked;       /* frames since the choices last asked */

void TouchSet(bool down, int x, int y, bool presses) {
    g_down = down;
    g_presses = presses;
    if (down) {
        g_x = x;
        g_y = y;
    }
}

/* The choice under the tap, or -1. */
static int TappedChoice(const uint8 *ram) {
    if (g_tap_y < CHOICE_TOP || g_tap_y >= CHOICE_BOTTOM)
        return -1;
    int choice = (g_tap_x >= CHOICE_COLUMN ? 2 : 0) + (g_tap_y >= CHOICE_MIDDLE);
    return choice < WramRead16(ram, WRAM_CHOICES) ? choice : -1;
}

static void WramOr16(uint8 *ram, uint32 addr, int bits) {
    ram[addr] |= (uint8)bits;
    ram[addr + 1] |= (uint8)(bits >> 8);
}

void MouseOnFrame(uint8 *ram) {
    if (g_down && !g_was_down) {
        g_waiting = g_in_control = true;
        g_age = 0;
    }
    if (g_down && (!g_was_down || !g_presses)) {  /* pointing, it's wherever it has been moved to */
        g_tap_x = g_x;
        g_tap_y = g_y;
    }
    g_was_down = g_down;
    if (WramRead16(ram, WRAM_PAD_HELD) & PAD_DIRECTIONS)
        g_in_control = g_waiting = false;
    if (g_waiting && !g_presses) {
        g_waiting = g_down || ++g_age < GIVE_UP_FRAMES;
    } else if (g_waiting && ++g_age > SETTLE_FRAMES) {
        const int choice = TappedChoice(ram);
        if (g_choice_asked <= SETTLE_FRAMES) {
            /* Off the choices, or they won't move: nothing to press. */
            g_waiting = choice >= 0 && g_age < GIVE_UP_FRAMES;
            g_press_left = choice >= 0 && WramRead16(ram, WRAM_CHOICE) == choice ? PRESS_FRAMES : 0;
        } else {
            g_press_left = PRESS_FRAMES;
        }
        if (g_press_left)
            g_waiting = false;
    }
    g_choice_asked++;
    const bool hold = g_press_left > 0;
    g_press_left -= g_press_left > 0;
    if (hold)
        WramOr16(ram, WRAM_PAD_HELD, PAD_A);
    if (hold && !g_held) {
        WramOr16(ram, WRAM_PAD_PRESSED, PAD_A);
        WramOr16(ram, WRAM_PAD1_PRESSED, PAD_A);
    }
    if (!hold && g_held)
        WramOr16(ram, WRAM_PAD_RELEASED, PAD_A);
    g_held = hold;
}

static int Clamp(int value, int least, int most) { return value < least ? least : value > most ? most : value; }

/* Stack on entry: return, saved S, which pad. Returns as the original would, with the doubled pad
 * number left in X. */
static RecompReturn Answer(CpuState *cpu, int motion) {
    cpu->X = (uint16)(WramRead16(cpu->ram, (uint32)cpu->S + 5) * 2);
    cpu->A = (uint16)motion;
    cpu->S += 2;
    return RECOMP_RETURN_NORMAL;
}

static bool HandAsks(const CpuState *cpu, const uint16 *sites) {
    return WramRead16(cpu->ram, (uint32)cpu->S + 1) == sites[cpu->ram[WRAM_PVS_PART]];
}

static int HandMotion(const CpuState *cpu, int place, int field) {
    uint16 object = WramRead16(cpu->ram, (uint16)(cpu->D + OBJECT_POINTER_REG));
    return g_in_control ? place - (int16)WramRead16(cpu->ram, (uint16)(object + field)) : 0;
}

/* One step towards the tapped choice: 1 down or right, -1 up or left. Up and left come first, as
 * there can be a gap at the bottom right and never at the top left. */
typedef struct Step {
    int across, down;
} Step;

static Step NextStep(const uint8 *ram) {
    const int wanted = g_waiting ? TappedChoice(ram) : -1, now = WramRead16(ram, WRAM_CHOICE);
    const int across = (wanted >> 1) - (now >> 1), down = (wanted & 1) - (now & 1);
    g_choice_asked = 0;
    if (wanted < 0 || wanted == now)
        return (Step){0, 0};
    if (down < 0)
        return (Step){0, -1};
    return across ? (Step){across, 0} : (Step){0, 1};
}

RecompReturn HleMouseX(CpuState *cpu);
RecompReturn HleMouseY(CpuState *cpu);

/* $C0:D279. */
RecompReturn HleMouseX(CpuState *cpu) {
    if (HandAsks(cpu, kHandX))
        return Answer(cpu, HandMotion(cpu, Clamp(g_x, HAND_LEFT, HAND_RIGHT), OBJECT_X));
    return Answer(cpu, NextStep(cpu->ram).across * STEP);
}

/* $C0:D289. */
RecompReturn HleMouseY(CpuState *cpu) {
    if (HandAsks(cpu, kHandY))
        return Answer(cpu, HandMotion(cpu, Clamp(g_y, HAND_TOP, HAND_BOTTOM), OBJECT_Y));
    return Answer(cpu, NextStep(cpu->ram).down * STEP);
}
