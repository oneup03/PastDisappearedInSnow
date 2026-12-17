#pragma once
#include "types.h"

/* The little of SDL that src/ uses, for the 3DS. The audio stream is in runtime/audio_stream.c. */
#define SNESRECOMP_SDL3 1

/* There's no keyboard: src/title.c finds no key down. */
static inline const bool *SDL_GetKeyboardState(int *count) {
    static const bool none[1];
    *count = 1;
    return none;
}

typedef struct SDL_AtomicInt {
    int value;
} SDL_AtomicInt;
static inline int SDL_GetAtomicInt(SDL_AtomicInt *a) { return __atomic_load_n(&a->value, __ATOMIC_ACQUIRE); }
static inline void SDL_SetAtomicInt(SDL_AtomicInt *a, int value) { __atomic_store_n(&a->value, value, __ATOMIC_RELEASE); }

typedef struct SDL_AudioStream SDL_AudioStream;
typedef struct SDL_AudioSpec {
    int format, channels, freq;
} SDL_AudioSpec;
enum { SDL_AUDIO_S16 = 1, SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK = 0 };

SDL_AudioStream *SDL_OpenAudioDeviceStream(int device, const SDL_AudioSpec *spec, void *callback, void *user);
void SDL_ResumeAudioStreamDevice(SDL_AudioStream *stream);
void SDL_DestroyAudioStream(SDL_AudioStream *stream);
void SDL_ClearAudioStream(SDL_AudioStream *stream);
bool SDL_PutAudioStreamData(SDL_AudioStream *stream, const void *data, int bytes);
int SDL_GetAudioStreamQueued(SDL_AudioStream *stream);
void SDL_SetAudioStreamGain(SDL_AudioStream *stream, float gain);
void SDL_SetAudioStreamFrequencyRatio(SDL_AudioStream *stream, float ratio);
static inline const char *SDL_GetError(void) { return ""; }
