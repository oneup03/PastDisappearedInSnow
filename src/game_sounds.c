/* The game's own sounds, recorded from the sound chip: the typing, the cursor, the alarm, the
 * jingles. Each bank is a list of blocks in the ROM for the sound CPU's memory, the driver among
 * them. With one loaded, a number in port 0 plays music and in port 1 an effect, and the driver
 * says in port 3 when it has taken it, as the game's own code at $C0:C2E4 does it. */
#include "game_sounds.h"

#include <stdlib.h>
#include <string.h>

#include "snes/apu.h"
#include "snes/dsp.h"

enum {
    FIRST_BANK = 0x10000,
    SECOND_BANK = 0x40000,
    IMAGE_SIZE = 0x100000,
    CYCLES_A_SAMPLE = 32,
    SAMPLES_A_FRAME = 533,
    SILENT_LEVEL = 4,          /* of 32768 */
    SILENT_SAMPLES = 16000,    /* this long under it: the sound has ended */
    WAKE_SAMPLES = 8000,       /* for a driver to set itself up */
    START_SAMPLES = 64000,     /* a sound that hasn't started by now isn't one */
    BOOT_ROM_CLEARS = 0xF0, BOOT_ROM_STACK = 0xEF,
    STOP = 0xFF,
};

static Apu *g_apu;
static uint8 *g_ready;  /* the chip's state with the driver waiting, to start each sound from */
static size_t g_ready_size, g_ready_at;
static bool g_loading;

static void Copy(SaveLoadInfo *info, void *data, size_t size) {
    (void)info;
    if (g_loading) {
        memcpy(data, g_ready + g_ready_at, size);
    } else {
        if (g_ready_at + size > g_ready_size) {
            g_ready_size = (g_ready_at + size) * 2;
            g_ready = (uint8 *)realloc(g_ready, g_ready_size);
            if (!g_ready)
                abort();
        }
        memcpy(g_ready + g_ready_at, data, size);
    }
    g_ready_at += size;
}

static void State(bool load) {
    SaveLoadInfo info = {.func = Copy};
    g_loading = load;
    g_ready_at = 0;
    apu_saveload(g_apu, &info);
}

static void Run(int samples, int16 *out) {
    int16 unheard[SAMPLES_A_FRAME * GAME_SOUND_CHANNELS];
    while (samples > 0) {
        int count = samples < SAMPLES_A_FRAME ? samples : SAMPLES_A_FRAME;
        apu_runCycles(g_apu, (uint32_t)(count * CYCLES_A_SAMPLE));
        int got = (int)dsp_getSamples(g_apu->dsp, out ? out : unheard, count);
        if (out) {
            memset(out + got * GAME_SOUND_CHANNELS, 0, (size_t)((count - got) * GAME_SOUND_CHANNELS) * sizeof(int16));
            out += count * GAME_SOUND_CHANNELS;
        }
        samples -= count;
    }
}

bool GameSoundsStart(const uint8 *image, int bank) {
    uint32 at = bank ? SECOND_BANK : FIRST_BANK;
    if (!g_apu)
        g_apu = apu_init();
    if (!g_apu)
        return false;
    if (!bank) {
        apu_reset(g_apu);
        Run(WAKE_SAMPLES, NULL);  /* the boot ROM, until it waits for a program */
    } else if (!GameSoundsStart(image, 0)) {  /* the second only replaces some of the first */
        return false;
    }
    uint32 start = 0;
    for (;;) {
        if (at + 4 > IMAGE_SIZE)
            return false;
        uint32 size = image[at] | (uint32)image[at + 1] << 8, to = image[at + 2] | (uint32)image[at + 3] << 8;
        at += 4;
        if (!size) {
            start = to;
            break;
        }
        if (at + size > IMAGE_SIZE || to + size > sizeof(g_apu->ram))
            return false;
        memcpy(g_apu->ram + to, image + at, size);
        at += size;
    }
    if (!bank) {
        /* As the chip's boot ROM leaves it, going to a program. The driver takes the second bank
         * in itself, and carries on. */
        Spc *spc = g_apu->spc;
        memset(g_apu->ram, 0, BOOT_ROM_CLEARS);
        spc->pc = (uint16_t)start;
        spc->sp = BOOT_ROM_STACK;
        spc->p = spc->i = spc->stopped = false;
    }
    Run(WAKE_SAMPLES, NULL);
    for (int port = 0; port < 2; port++)
        apu_writePortNow(g_apu, (uint8_t)port, STOP);
    Run(SAMPLES_A_FRAME * 2, NULL);
    for (int port = 0; port < 2; port++)
        apu_writePortNow(g_apu, (uint8_t)port, 0);
    Run(WAKE_SAMPLES, NULL);
    State(false);
    return true;
}

static bool Silent(const int16 *pcm, int samples) {
    for (int i = 0; i < samples * GAME_SOUND_CHANNELS; i++) {
        if (abs(pcm[i]) > SILENT_LEVEL)
            return false;
    }
    return true;
}

int16 *GameSoundRender(bool music, int number, long most, long *samples, bool *ended) {
    const int port = music ? 0 : 1;
    const uint8 taken = music ? 0x01 : 0x10;
    if (!g_ready)
        return NULL;
    int16 *pcm = (int16 *)malloc((size_t)(most + SAMPLES_A_FRAME) * GAME_SOUND_CHANNELS * sizeof(int16));
    if (!pcm)
        return NULL;
    State(true);
    apu_writePortNow(g_apu, (uint8_t)port, (uint8_t)number);
    long at = 0, last = 0, first = -1;
    bool asked = true;
    *ended = false;
    while (at < most && !*ended) {
        Run(SAMPLES_A_FRAME, pcm + at * GAME_SOUND_CHANNELS);
        if (asked && (g_apu->outPorts[3] & taken)) {
            apu_writePortNow(g_apu, (uint8_t)port, 0);
            asked = false;
        }
        if (!Silent(pcm + at * GAME_SOUND_CHANNELS, SAMPLES_A_FRAME)) {
            first = first < 0 ? at : first;
            last = at + SAMPLES_A_FRAME;
        }
        at += SAMPLES_A_FRAME;
        *ended = first < 0 ? at >= START_SAMPLES : at - last >= SILENT_SAMPLES;
    }
    if (first < 0) {
        free(pcm);
        return NULL;
    }
    *samples = *ended ? last : most;
    return pcm;
}

void GameSoundsStop(void) {
    if (g_apu)
        apu_free(g_apu);
    g_apu = NULL;
    free(g_ready);
    g_ready = NULL;
    g_ready_size = 0;
}
