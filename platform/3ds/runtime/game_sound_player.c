#include "game_sound_player.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game_sounds.h"
#include "host_paths.h"
#include "qoa.h"

enum {
    FORMAT = 1,
    NUMBERS = GAME_SOUND_EFFECTS + GAME_SOUND_MUSIC,
    /* Not sounds: what the driver takes these for. */
    ASK_FADE = 0xFC, ASK_STOP = 0xFF,
};

typedef struct Sound {
    const int16 *pcm;
    int samples, channels;
} Sound;

static Sound g_sounds[GAME_SOUND_BANKS][NUMBERS];
static int g_bank;
static int16 *g_memory;

/* As src/export_3ds.c writes them. */
typedef struct SoundsHeader {
    char magic[4];
    uint32 format, count;
} SoundsHeader;

typedef struct SoundEntry {
    uint8 bank, music, number, channels;
    uint32 samples, at, size;
} SoundEntry;

static uint8 *ReadFile(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long length = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8 *bytes = length > 0 ? (uint8 *)malloc((size_t)length) : NULL;
    if (bytes && fread(bytes, 1, (size_t)length, f) != (size_t)length) {
        free(bytes);
        bytes = NULL;
    }
    fclose(f);
    *size = (size_t)length;
    return bytes;
}

/* They're short, 80 seconds in all, so all are decoded now, to start at once when they're asked for. */
static bool Decode(const uint8 *bytes, size_t size) {
    SoundsHeader header;
    if (size < sizeof(header))
        return false;
    memcpy(&header, bytes, sizeof(header));
    if (memcmp(header.magic, "PVSS", 4) != 0 || header.format != FORMAT ||
        size < sizeof(header) + header.count * sizeof(SoundEntry))
        return false;
    size_t total = 0;
    for (int pass = 0; pass < 2; pass++) {
        if (pass && !(g_memory = (int16 *)SoundMemory(total * sizeof(int16))))
            return false;
        size_t used = 0;
        for (uint32 i = 0; i < header.count; i++) {
            SoundEntry e;
            memcpy(&e, bytes + sizeof(header) + i * sizeof(e), sizeof(e));
            const int number = e.music ? GAME_SOUND_EFFECTS + e.number : e.number;
            if (e.bank >= GAME_SOUND_BANKS || number >= NUMBERS || e.channels < 1 || e.channels > 2 || e.at > size ||
                e.size > size - e.at)
                return false;
            if (pass) {
                int16 *pcm = g_memory + used;
                qoa_desc qoa = {.channels = e.channels, .samplerate = GAME_SOUND_RATE, .samples = e.samples};
                uint32 from = 0;
                for (uint32 done = 0; done < e.samples;) {
                    int16 frame[QOA_FRAME_LEN * 2];
                    unsigned got = 0;
                    unsigned took = qoa_decode_frame(bytes + e.at + from, e.size - from, &qoa, frame, &got);
                    if (!took || got > e.samples - done)
                        return false;
                    memcpy(pcm + done * e.channels, frame, got * e.channels * sizeof(int16));
                    from += took;
                    done += got;
                }
                g_sounds[e.bank][number] = (Sound){pcm, (int)e.samples, e.channels};
            }
            used += (size_t)e.samples * e.channels;
        }
        total = used;
    }
    SoundMemoryFlush(g_memory, total * sizeof(int16));
    return true;
}

bool GameSoundsLoad(const char *part) {
    char leaf[64], path[300];
    for (int voice = 0; voice < SOUND_VOICES; voice++)
        SoundStop(voice, false);
    memset(g_sounds, 0, sizeof(g_sounds));
    if (g_memory)
        SoundMemoryFree(g_memory);
    g_memory = NULL;
    g_bank = 0;
    snprintf(leaf, sizeof(leaf), "audio/%s_sounds.bin", part);
    snesrecomp_exe_dir_path(leaf, path, sizeof(path));
    size_t size = 0;
    uint8 *bytes = ReadFile(path, &size);
    bool good = bytes && Decode(bytes, size);
    free(bytes);
    if (!good) {
        memset(g_sounds, 0, sizeof(g_sounds));
        fprintf(stderr, "[sound] no %s, or it isn't as it should be\n", leaf);
    }
    return good;
}

void GameSoundsBank(bool second) { g_bank = second; }

void GameSoundAsk(bool music, uint8 number) {
    const int voice = music ? SOUND_MUSIC : SOUND_EFFECT;
    if (number == ASK_STOP || number == ASK_FADE) {
        SoundStop(voice, number == ASK_FADE);
        return;
    }
    if (number >= (music ? GAME_SOUND_MUSIC : GAME_SOUND_EFFECTS))
        return;
    const Sound *sound = &g_sounds[g_bank][music ? GAME_SOUND_EFFECTS + number : number];
    if (sound->samples)
        SoundPlay(voice, sound->pcm, sound->samples, sound->channels);
}
