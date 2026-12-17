/* The 3DS's side of the sound: the DSP, through OpenDSP's firmware so that nobody has to dump the
 * console's own, and the thread that reads from the SD card. */
#include "sound.h"

#include <3ds.h>
#include <opendsp.h>
#include <string.h>

#include "audio_stream.h"
#include "game_sound_player.h"
#include "read_ahead.h"

enum {
    RATE = 32000,
    BROADCAST = 2,  /* its voice, after SOUND_EFFECT and SOUND_MUSIC */
    PIECE = 512,    /* samples: 16 ms, three of them waiting */
    PIECES = 3,
    FADE_FRAMES = 160,  /* of the DSP's, 4.9 ms each, for the game's own music */
    READ_STACK = 16 * 1024,
    READ_JOBS = 16,
};

static bool g_on;
static LightLock g_lock;

/* ---- the broadcast ------------------------------------------------------------------ */

static int16 *g_pieces;
static ndspWaveBuf g_waiting[PIECES];
/* Playback asks for half a per cent more or less whenever it's 30 ms off the game's clock. The DSP's
 * clock is always a little off that one, so left at that, the pitch would keep stepping. What's asked
 * for on average is learned here, over some seconds, and kept to. */
static float g_steady = 1.0f, g_rate;
static const float kLearn = 1.0f / 2048, kMostLearned = 0.01f;

/* ---- the game's own ----------------------------------------------------------------- */

typedef struct Voice {
    ndspWaveBuf sound;
    int fading;  /* frames left, or 0 */
} Voice;
static Voice g_voices[SOUND_VOICES];

static void SetVolume(int voice, float volume) {
    float mix[12] = {volume, volume};
    ndspChnSetMix(voice, mix);
}

void *SoundMemory(size_t size) { return linearAlloc(size); }
void SoundMemoryFree(void *at) { linearFree(at); }
void SoundMemoryFlush(const void *at, size_t size) { DSP_FlushDataCache(at, size); }

void SoundPlay(int voice, const int16 *pcm, int samples, int channels) {
    if (!g_on)
        return;
    Voice *v = &g_voices[voice];
    LightLock_Lock(&g_lock);
    ndspChnReset(voice);  /* (which also ends a pause) */
    ndspChnSetInterp(voice, NDSP_INTERP_LINEAR);
    ndspChnSetRate(voice, RATE);
    ndspChnSetFormat(voice, channels == 2 ? NDSP_FORMAT_STEREO_PCM16 : NDSP_FORMAT_MONO_PCM16);
    SetVolume(voice, 1.0f);
    v->fading = 0;
    memset(&v->sound, 0, sizeof(v->sound));
    v->sound.data_vaddr = pcm;
    v->sound.nsamples = (u32)samples;
    ndspChnWaveBufAdd(voice, &v->sound);
    LightLock_Unlock(&g_lock);
}

void SoundStop(int voice, bool fade) {
    if (!g_on)
        return;
    LightLock_Lock(&g_lock);
    if (fade)
        g_voices[voice].fading = FADE_FRAMES;
    else
        ndspChnWaveBufClear(voice);
    LightLock_Unlock(&g_lock);
}

void SoundPause(bool paused) {
    if (!g_on)
        return;
    for (int i = 0; i < SOUND_VOICES; i++)
        ndspChnSetPaused(i, paused);
}

/* Each time the DSP has finished a frame, on libctru's sound thread. */
static void OnFrame(void *unused) {
    (void)unused;
    const float ratio = AudioStreamRatio();
    g_steady += (ratio - 1.0f) * kLearn;
    g_steady = g_steady > 1.0f + kMostLearned ? 1.0f + kMostLearned : g_steady < 1.0f - kMostLearned ? 1.0f - kMostLearned : g_steady;
    const float rate = RATE * g_steady * ratio;
    if (rate != g_rate) {
        g_rate = rate;
        ndspChnSetRate(BROADCAST, rate);
    }
    for (int i = 0; i < PIECES; i++) {
        ndspWaveBuf *piece = &g_waiting[i];
        if (piece->status != NDSP_WBUF_DONE && piece->status != NDSP_WBUF_FREE)
            continue;
        AudioStreamPull((int16 *)piece->data_pcm16, PIECE);
        DSP_FlushDataCache(piece->data_pcm16, PIECE * 2 * sizeof(int16));
        ndspChnWaveBufAdd(BROADCAST, piece);
    }
    if (LightLock_TryLock(&g_lock) == 0) {
        for (int i = 0; i < SOUND_VOICES; i++) {
            if (!g_voices[i].fading)
                continue;
            if (--g_voices[i].fading)
                SetVolume(i, (float)g_voices[i].fading / FADE_FRAMES);
            else
                ndspChnWaveBufClear(i);
        }
        LightLock_Unlock(&g_lock);
    }
}

/* ---- reading from the SD card --------------------------------------------------------- */

static ReadJob *g_jobs[READ_JOBS];
static u32 g_job_put, g_job_taken;
static LightSemaphore g_job_count;
static Thread g_reader;
static bool g_reader_stop;

static void Read(ReadJob *job) {
    int got = fseek(job->file, job->at, SEEK_SET) == 0 ? (int)fread(job->to, 1, (size_t)job->size, job->file) : 0;
    ReadJobFinish(job, got);
}

static void ReaderMain(void *unused) {
    (void)unused;
    for (;;) {
        LightSemaphore_Acquire(&g_job_count, 1);
        if (g_job_taken == __atomic_load_n(&g_job_put, __ATOMIC_ACQUIRE)) {
            if (g_reader_stop)
                return;
            continue;
        }
        ReadJob *job = g_jobs[g_job_taken % READ_JOBS];
        __atomic_store_n(&g_job_taken, g_job_taken + 1, __ATOMIC_RELEASE);
        Read(job);
    }
}

void ReadJobStart(ReadJob *job) {
    if (!g_reader || g_job_put - __atomic_load_n(&g_job_taken, __ATOMIC_ACQUIRE) == READ_JOBS) {
        Read(job);
        return;
    }
    g_jobs[g_job_put % READ_JOBS] = job;
    __atomic_store_n(&g_job_put, g_job_put + 1, __ATOMIC_RELEASE);
    LightSemaphore_Release(&g_job_count, 1);
}

/* ---- starting and stopping -------------------------------------------------------------- */

bool SoundInit(void) {
    s32 priority = 0x30;
    svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
    LightSemaphore_Init(&g_job_count, 0, READ_JOBS);
    /* Above the game's, as it's nearly always waiting for the card and each wake is short. */
    g_reader = threadCreate(ReaderMain, NULL, READ_STACK, priority - 1, -2, false);
    LightLock_Init(&g_lock);
    if (R_FAILED(opendspInit()))
        return false;
    g_pieces = (int16 *)linearAlloc(PIECES * PIECE * 2 * sizeof(int16));
    if (!g_pieces) {
        opendspExit();
        return false;
    }
    memset(g_pieces, 0, PIECES * PIECE * 2 * sizeof(int16));
    ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    ndspChnReset(BROADCAST);
    ndspChnSetInterp(BROADCAST, NDSP_INTERP_LINEAR);
    ndspChnSetRate(BROADCAST, RATE);
    ndspChnSetFormat(BROADCAST, NDSP_FORMAT_STEREO_PCM16);
    SetVolume(BROADCAST, 1.0f);
    for (int i = 0; i < PIECES; i++) {
        memset(&g_waiting[i], 0, sizeof(g_waiting[i]));
        g_waiting[i].data_pcm16 = g_pieces + i * PIECE * 2;
        g_waiting[i].nsamples = PIECE;
    }
    g_on = true;
    ndspSetCallback(OnFrame, NULL);
    return true;
}

void SoundExit(void) {
    if (g_on) {
        g_on = false;
        ndspSetCallback(NULL, NULL);
        for (int i = 0; i <= BROADCAST; i++)
            ndspChnWaveBufClear(i);
        opendspExit();
        linearFree(g_pieces);
    }
    if (g_reader) {
        g_reader_stop = true;
        LightSemaphore_Release(&g_job_count, 1);
        threadJoin(g_reader, U64_MAX);
        threadFree(g_reader);
        g_reader = NULL;
    }
}
