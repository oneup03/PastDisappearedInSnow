#include "audio_stream.h"

#include <string.h>

#include "desktop/sdl_compat.h"

/* A ring of half a second: src/audio.c keeps a fifth of a second in it, and adds up to 2,048
 * samples at a time, so it's never full: not even if nothing is taking them, as when there's no
 * sound hardware. Places only ever go up, and wrap as they're used. */
enum { RING = 16384, CHANNELS = 2 };

struct SDL_AudioStream {
    int16 ring[RING][CHANNELS];
    uint32 put, taken;  /* samples so far, each changed by one side only */
    uint32 cleared;     /* nothing before here is to be heard: the side that puts sets it */
    float gain, ratio;
    float heard_gain;   /* the taking side's */
    bool paused;
    int gaps;
};
static struct SDL_AudioStream g_stream;

static uint32 Load(const uint32 *at) { return __atomic_load_n(at, __ATOMIC_ACQUIRE); }
static void Store(uint32 *at, uint32 value) { __atomic_store_n(at, value, __ATOMIC_RELEASE); }

/* Where the next sample to be heard is: what's been taken, or past what was cleared. */
static uint32 Next(const struct SDL_AudioStream *s) {
    uint32 taken = Load(&s->taken), cleared = Load(&s->cleared);
    return (int32)(cleared - taken) > 0 ? cleared : taken;
}

SDL_AudioStream *SDL_OpenAudioDeviceStream(int device, const SDL_AudioSpec *spec, void *callback, void *user) {
    (void)device, (void)spec, (void)callback, (void)user;
    g_stream.gain = g_stream.ratio = 1.0f;
    return &g_stream;
}

void SDL_ResumeAudioStreamDevice(SDL_AudioStream *s) { (void)s; }
void SDL_DestroyAudioStream(SDL_AudioStream *s) { SDL_ClearAudioStream(s); }
void SDL_ClearAudioStream(SDL_AudioStream *s) { Store(&s->cleared, s->put); }
int SDL_GetAudioStreamQueued(SDL_AudioStream *s) { return (int)((s->put - Next(s)) * CHANNELS * sizeof(int16)); }
void SDL_SetAudioStreamGain(SDL_AudioStream *s, float gain) { s->gain = gain; }
void SDL_SetAudioStreamFrequencyRatio(SDL_AudioStream *s, float ratio) { s->ratio = ratio; }

bool SDL_PutAudioStreamData(SDL_AudioStream *s, const void *data, int bytes) {
    const int16 *from = (const int16 *)data;
    uint32 count = (uint32)bytes / (CHANNELS * sizeof(int16)), room = RING - (s->put - Next(s));
    count = count < room ? count : room;
    for (uint32 done = 0; done < count;) {
        uint32 at = (s->put + done) % RING, run = RING - at < count - done ? RING - at : count - done;
        memcpy(s->ring[at], from + done * CHANNELS, run * CHANNELS * sizeof(int16));
        done += run;
    }
    Store(&s->put, s->put + count);
    return true;
}

void AudioStreamPull(int16 *out, int samples) {
    struct SDL_AudioStream *s = &g_stream;
    const uint32 next = Next(s), there = s->paused ? 0 : Load(&s->put) - next;
    const int count = there < (uint32)samples ? (int)there : samples;
    s->gaps += count > 0 && count < samples;
    const float step = (s->gain - s->heard_gain) / (float)samples;
    float gain = s->heard_gain;
    if (s->paused) {
        memset(out, 0, (size_t)samples * CHANNELS * sizeof(int16));
        s->heard_gain = 0;  /* to come back in gently */
        return;
    }
    if (gain == 1.0f && step == 0) {
        for (int done = 0; done < count;) {
            int at = (int)((next + (uint32)done) % RING), run = RING - at < count - done ? RING - at : count - done;
            memcpy(out + done * CHANNELS, s->ring[at], (size_t)run * CHANNELS * sizeof(int16));
            done += run;
        }
    } else {
        for (int i = 0; i < count; i++) {
            const int16 *from = s->ring[(next + (uint32)i) % RING];
            gain += step;
            for (int c = 0; c < CHANNELS; c++)
                out[i * CHANNELS + c] = (int16)((float)from[c] * gain);
        }
    }
    memset(out + count * CHANNELS, 0, (size_t)(samples - count) * CHANNELS * sizeof(int16));
    s->heard_gain = s->gain;
    Store(&s->taken, next + (uint32)count);
}

int AudioStreamGaps(void) { return g_stream.gaps; }
void AudioStreamPause(bool paused) { g_stream.paused = paused; }

float AudioStreamRatio(void) { return g_stream.ratio > 0 ? g_stream.ratio : 1.0f; }
