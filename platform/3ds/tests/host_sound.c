/* The platform's side of the sound, on a PC: files in place of speakers, and no thread to read. */
#include "host_sound.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_stream.h"
#include "game_sound_player.h"
#include "read_ahead.h"

enum { RATE = 32000, MOST = 1024, FADE_SAMPLES = 25000 };
static const double kFramesPerSecond = 60.0988;

static FILE *g_out, *g_own;
static double g_part_sample;
static struct {
    const int16 *pcm;
    int at, samples, channels, fading;
} g_voices[SOUND_VOICES];

void ReadJobStart(ReadJob *job) {
    ReadJobFinish(job, fseek(job->file, job->at, SEEK_SET) == 0 ? (int)fread(job->to, 1, (size_t)job->size, job->file) : 0);
}

void *SoundMemory(size_t size) { return malloc(size); }
void SoundMemoryFree(void *at) { free(at); }
void SoundMemoryFlush(const void *at, size_t size) { (void)at, (void)size; }

void SoundPlay(int voice, const int16 *pcm, int samples, int channels) {
    g_voices[voice].pcm = pcm;
    g_voices[voice].at = g_voices[voice].fading = 0;
    g_voices[voice].samples = samples;
    g_voices[voice].channels = channels;
}

void SoundStop(int voice, bool fade) {
    if (fade)
        g_voices[voice].fading = FADE_SAMPLES;
    else
        g_voices[voice].samples = 0;
}

bool HostSoundOpen(const char *path) {
    char own[1024];
    snprintf(own, sizeof(own), "%s.own", path);
    g_out = fopen(path, "wb");
    g_own = fopen(own, "wb");
    return g_out && g_own;
}

void HostSoundFrame(void) {
    int16 pcm[MOST * 2], own[MOST * 2];
    g_part_sample += RATE / kFramesPerSecond * AudioStreamRatio();
    const int count = (int)g_part_sample;
    g_part_sample -= count;
    AudioStreamPull(pcm, count);
    for (int i = 0; i < count; i++) {
        int sum[2] = {0};
        for (int v = 0; v < SOUND_VOICES; v++) {
            if (g_voices[v].at >= g_voices[v].samples)
                continue;
            const int16 *from = g_voices[v].pcm + g_voices[v].at++ * g_voices[v].channels;
            float gain = 1;
            if (g_voices[v].fading) {
                gain = (float)--g_voices[v].fading / FADE_SAMPLES;
                g_voices[v].samples = g_voices[v].fading ? g_voices[v].samples : 0;
            }
            for (int c = 0; c < 2; c++)
                sum[c] += (int)((float)from[c % g_voices[v].channels] * gain);
        }
        for (int c = 0; c < 2; c++)
            own[i * 2 + c] = (int16)(sum[c] > 32767 ? 32767 : sum[c] < -32768 ? -32768 : sum[c]);
    }
    fwrite(pcm, 4, (size_t)count, g_out);
    fwrite(own, 4, (size_t)count, g_own);
}

void HostSoundClose(void) {
    fclose(g_out);
    fclose(g_own);
}
