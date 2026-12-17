/* The broadcast's radio audio.
 *
 * The original stream ran alongside the game and took no notice of what the player did,
 * so a recording is simply a timeline: each part has straight lines from the broadcast
 * clock to places in its recording (data/cues). Every frame, the player asks where the
 * clock says the audio should be and steers towards it, so pausing, fast-forward, save
 * states and rewind all land in the right place with no state of their own.
 *
 * The investigation music repeats exactly, and the person who recorded it was playing
 * along, so the recording has their sound effects in it. Each repeat has them in different
 * places, so for each slice of a loop the cue file names the repeat that's cleanest there.
 * Playback works in "logical" recording time, which maps to whichever repeat is the clean
 * one. When unlimited mode stops the clock, logical time just goes round the loop.
 *
 * A background thread then makes each loop cleaner still (src/loop_render.c) and keeps the
 * result beside the recordings. Once a loop's is ready, it's what plays. Until then, or if
 * a recording it needs is missing, the takes do.
 *
 * Elsewhere the recording plays as it is, which is right wherever its sounds are the game's own.
 * In the player's turn the game plays their sounds itself, so the cue file names the stretches
 * of music there (`filter =`), and the same thread takes the original player's sounds off them
 * (src/loop_clean.c). Those are long, so they stay on disk and play from there.
 */
#include "audio.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#define TraceTruncate(f, at) _chsize(_fileno(f), (long)(at))
#else
#include <unistd.h>
#define TraceTruncate(f, at) ftruncate(fileno(f), (off_t)(at))
#endif

#include "audio_parts.h"
#include "bsx_wram.h"
#include "common_rtl.h"
#include "desktop/sdl_compat.h"
#include "pacing.h"
#include "script.h"
#include "session.h"
#include "soundtrack.h"

enum {
    FRAMES_PER_MINUTE = 3606,
    RENDERED_BLOCK_SAMPLES = 2048,
    CLOCK_MINUTE_ROLLED = 0x40,
    BROADCAST_HOUR = 18,
};

static const double kQueueSeconds = 0.20;
static const double kWrappedSeconds = 1800.0;  /* a scene this far after the clock: it wrapped */
static const int kSteadyFrames = 15;           /* a quarter of a second */
/* Playback follows the clock by playing a little faster or slower: from kNudgeSeconds out, by
 * kNudgeRatio and more the further out it is, up to kNudgeMost. That rides out a machine running a
 * per cent or two slow, or a stall of a few tenths of a second, which used to dip through silence
 * once it passed a quarter of a second. Past kResyncSeconds it does jump. */
static const double kResyncSeconds = 0.5;
static const double kNudgeSeconds = 0.03;
static const float kNudgeRatio = 0.005f, kNudgeMore = 0.06f, kNudgeMost = 0.02f;
static const double kFramesPerSecond = 60.0988;
static const float kFadeStep = 1.0f / 15.0f;
static const double kRecheckSeconds = 1.0;   /* while a filtered stretch is still being rendered */

/* Cleaning that stands in for a second take, so the first time through can play it too. */
static bool CleansTheTake(const Loop *loop) { return loop->clean.filter || loop->clean.copy_count || loop->clean.bar_count; }

static SDL_AudioStream *g_stream;
static int g_stream_rate;
static int g_current_part = -1;
static double g_logical;      /* the recording time of the next sample to decode */
static bool g_positioned;     /* false: must start from where the clock says */
static bool g_scripted;            /* not the player's turn: the recording plays as it is */
static const Loop *g_scene_loop;   /* the player's turn: the scene's music where no loop is playing */
static bool g_dip_pending;         /* the music changes: dip through silence to the new one */
static long g_block_samples;  /* left to play before the next look at the cue data */
static float g_read_gain[CHANNELS] = {1.0f, 1.0f};
static const Loop *g_rendered;   /* when a loop's clean pass is what's playing */
static long g_rendered_at, g_rendered_length;
static Filtered *g_filtered;     /* or a filtered stretch, read from its file */
static long g_filtered_at;
static float g_gain = 1.0f;
static float g_soundtrack;   /* how far a soundtrack version has faded in over this */
static bool g_use_recording = true;

static bool OpenStream(int rate) {
    if (g_stream && g_stream_rate == rate)
        return true;
    if (g_stream)
        SDL_DestroyAudioStream(g_stream);
    SDL_AudioSpec spec = {SDL_AUDIO_S16, CHANNELS, rate};
    g_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    g_stream_rate = rate;
    if (!g_stream) {
        fprintf(stderr, "[audio] no audio stream: %s\n", SDL_GetError());
        return false;
    }
    SDL_ResumeAudioStreamDevice(g_stream);
    return true;
}

static double ClockToMedia(const AudioPart *p, double clock) {
    const MapSegment *segment = &p->map[0];
    for (int i = 1; i < p->map_count; i++) {
        if (clock >= p->map[i].clock_from)
            segment = &p->map[i];
    }
    return (clock - segment->offset) / segment->rate;
}

static const Loop *LoopAt(const AudioPart *p, double media) {
    for (int i = 0; i < p->loop_count; i++) {
        if (media >= p->loops[i].start && media < p->loops[i].end)
            return &p->loops[i];
    }
    return NULL;
}

/* A track with only one take, once cleaned, plays its render the first time through as well:
 * there the render is the recording, cleaned, up to where its end starts to cross back into its
 * start. Until then, or -1 if not here. */
static double CleanedUntil(const AudioPart *p, double logical) {
    const Loop *loop = LoopAt(p, logical);
    if (!loop || !CleansTheTake(loop) || loop->take_count != 1 || loop->pass_count >= 2 ||
        !LoopReady(loop))
        return -1;
    const Take *take = &loop->takes[0];
    const double from = take->source - take->phase, until = from + loop->period - loop->fade;
    if (take->part >= 0 || fabs(remainder(from - loop->start, loop->period)) > 1e-6 || logical < from || logical >= until)
        return -1;
    return until;
}

/* In a scripted stretch where the broadcast goes on with the loop's own music, under nothing but
 * the game's sounds ("music =" lines), the loop's clean pass can play on, in step, and the game
 * makes every sound. The loop, if that's so here, and its pass is ready. */
static const Loop *MusicGoesOn(const AudioPart *p, double media, double *hold_for) {
    for (int i = 0; i < p->music_count; i++) {
        const Kept *m = &p->music[i];
        if (media < m->from && m->from - media < *hold_for)
            *hold_for = m->from - media;
        if (media < m->from || media >= m->to)
            continue;
        const Loop *loop = LoopAt(p, media);
        const double left = m->to - media;
        if (!loop)
            return NULL;
        if (LoopReady(loop)) {
            *hold_for = left;
            return loop;
        }
        *hold_for = left < kRecheckSeconds ? left : kRecheckSeconds;
        return NULL;
    }
    return NULL;
}

/* The recording as it is from a logical time, or its filtered render where there's one ready.
 * Holds no longer than either lasts. A stretch still being rendered is looked at again soon. */
static double Recorded(const AudioPart *p, double logical, double *hold_for) {
    const int rate = p->recording.sample_rate;
    const long at = lround(logical * rate);
    /* In any order: one written by hand can follow the rest. */
    for (int i = 0; i < p->filtered_count; i++) {
        Filtered *f = (Filtered *)&p->filtered[i];
        if (at >= f->first + f->samples)
            continue;
        if (at < f->first) {
            if ((double)(f->first - at) / rate < *hold_for)
                *hold_for = (double)(f->first - at) / rate;
            continue;
        }
        double left = (double)(f->first + f->samples - at) / rate;
        const int ready = SDL_GetAtomicInt(&f->ready);
        if (ready == FILTERED_RENDERED) {
            g_filtered = f;
            g_filtered_at = at - f->first;
        } else if (!ready && kRecheckSeconds < left) {
            left = kRecheckSeconds;
        }
        if (left < *hold_for)
            *hold_for = left;
        break;
    }
    return logical;
}

/* Where to read for a logical time, and how long that holds before looking again. Takes
 * are cut at particular samples, so this has to land on them exactly. Holding keeps to the
 * music: a voice over one pass of it is only for the first time through. */
static double PhysicalMedia(const AudioPart *p, double logical, const Loop *holding, const AudioPart **from, double *hold_for) {
    enum { A_LONG_TIME = 3600 };
    const int rate = p->recording.sample_rate;
    const double half_sample = 0.5 / rate;
    *hold_for = A_LONG_TIME;
    *from = p;
    g_read_gain[0] = g_read_gain[1] = 1.0f;
    g_rendered = NULL;
    g_filtered = NULL;
    /* A scripted stretch plays the recording as broadcast, voices and the game's own sounds and
     * all, as the original player could do nothing there, or the loop it goes on with. A turn
     * change decides again. */
    const bool goes_on = g_scripted && !holding && MusicGoesOn(p, logical + half_sample, hold_for);
    const double most = *hold_for;
    if (g_scripted && !holding && !goes_on)
        return Recorded(p, logical, hold_for);
    const double cleaned_until = holding || goes_on ? -1 : CleanedUntil(p, logical + half_sample);
    for (int i = 0; i < p->kept_count && !holding && !goes_on && cleaned_until < 0; i++) {
        if (logical + half_sample >= p->kept[i].from && logical + half_sample < p->kept[i].to) {
            *hold_for = p->kept[i].to - logical;
            return Recorded(p, logical, hold_for);
        }
    }
    /* A hold less than a period into its loop goes back to before the loop starts. In the
     * player's turn outside any loop, the scene's own music goes round at the phase it would have
     * at its start, so it carries on into the loop itself without a seam. */
    const Loop *loop = holding ? holding : LoopAt(p, logical);
    bool scene_music = false;
    if (!loop && g_scene_loop && g_scene_loop->take_count) {
        loop = g_scene_loop;
        scene_music = true;
    }
    if (!loop || !loop->take_count) {
        for (int i = 0; i < p->loop_count; i++) {
            if (p->loops[i].start > logical && p->loops[i].start - logical < *hold_for)
                *hold_for = p->loops[i].start - logical;
        }
        return Recorded(p, logical, hold_for);
    }
    double phase = fmod(logical - loop->start + half_sample, loop->period);
    phase = (phase < 0 ? phase + loop->period : phase) - half_sample;
    const Take *take = NULL;
    if (LoopReady(loop)) {
        g_rendered = loop;
        g_rendered_length = lround(loop->period * rate);
        g_rendered_at = lround(phase * rate);
        *hold_for = loop->period - phase;
        if (cleaned_until >= 0 && cleaned_until - logical < *hold_for)
            *hold_for = cleaned_until - logical;
    } else {
        take = &loop->takes[loop->take_count - 1];
        for (int i = 0; i < loop->take_count; i++) {
            if (phase + half_sample < loop->takes[i].phase + loop->takes[i].length) {
                take = &loop->takes[i];
                break;
            }
        }
        *hold_for = take->phase + take->length - phase;
    }
    if (scene_music && logical < loop->start && loop->start - logical < *hold_for)
        *hold_for = loop->start - logical;
    if (goes_on && most < *hold_for)
        *hold_for = most;
    for (int i = 0; i < p->kept_count && !holding && !goes_on; i++) {
        if (p->kept[i].from > logical + half_sample && p->kept[i].from - logical < *hold_for)
            *hold_for = p->kept[i].from - logical;
    }
    if (!take)
        return logical;
    if (take->part >= 0) {
        /* Without that part's recording, this one's has to do. */
        if (!PartLoad(take->part))
            return logical;
        *from = &g_parts[take->part];
    }
    g_read_gain[0] = take->gain[0];
    g_read_gain[1] = take->gain[1];
    return take->source + phase;
}

static void TraceDrop(long queued, int rate);

/* Development aid: PVS_TRACE_STEADY=1 has the queue run down by the game's frames, not by the
 * sound card's clock, so PVS_TRACE_PCM is what a machine keeping perfect time would play, however
 * slowly or quickly this one runs (turbo included). Nothing is heard meanwhile. */
static bool g_steady;
static double g_steady_queued;  /* samples */
static float g_steady_ratio = 1.0f;  /* the speed playback was last asked for, which the sound card would follow */

static bool Steady(void) {
    static int checked;
    if (!checked) {
        checked = 1;
        g_steady = getenv("PVS_TRACE_STEADY") != NULL;
    }
    return g_steady;
}

static long QueuedBytes(void) {
    return Steady() ? lround(g_steady_queued) * (long)(CHANNELS * sizeof(int16)) : SDL_GetAudioStreamQueued(g_stream);
}

/* Where one source's audio stops and another's starts, the wave jumps: a click. What's queued last
 * is remembered, and the first few milliseconds of the new source are shifted to start from it,
 * the shift running out over kSpliceSeconds. */
static const double kSpliceSeconds = 0.008;
enum { SPLICE_MOST = 512 };
static int16 g_last_out[CHANNELS];
static bool g_have_last;     /* false after the queue is cleared: nothing to carry on from */
static const void *g_source; /* what the last block read from, and where it got to */
static double g_source_end;
static int g_splice_left, g_splice_length;
static float g_splice_step[CHANNELS];

static void ClearQueue(void) {
    SDL_ClearAudioStream(g_stream);
    g_steady_queued = 0;
    g_have_last = false;
    g_splice_left = 0;
}

/* Start playing from a logical time, dropping what's queued. */
static void Reposition(const AudioPart *p, double logical) {
    const int rate = p->recording.sample_rate;
    TraceDrop(QueuedBytes(), rate);
    ClearQueue();
    g_logical = round(logical * rate) / rate;
    g_block_samples = 0;
    g_positioned = true;
    g_dip_pending = false;
    g_rendered = NULL;
    g_filtered = NULL;
    RecordingForget();
}

static double QueuedSeconds(const AudioPart *p) {
    return QueuedBytes() / (double)(CHANNELS * sizeof(int16) * (size_t)p->recording.sample_rate);
}

/* Where the audio that's playing right now has reached. */
static double PlayingMedia(const AudioPart *p) { return g_logical - QueuedSeconds(p); }

/* Development aid: PVS_TRACE_PCM=<file> keeps a copy of what's heard, near enough: everything sent
 * to the stream, less what a reposition drops, faded either side of it as the gain is. */
static FILE *g_trace_pcm;
static long g_trace_fade_in, g_trace_fade_length;

static FILE *TracePcmFile(void) {
    static int checked;
    if (!checked) {
        checked = 1;
        const char *path = getenv("PVS_TRACE_PCM");
        g_trace_pcm = path ? fopen(path, "wb+") : NULL;
    }
    return g_trace_pcm;
}

static float TraceRamp(long step, long steps) { return steps > 0 ? (float)step / (float)steps : 1.0f; }

static void TracePcm(const int16 *pcm, int samples) {
    FILE *f = TracePcmFile();
    if (!f)
        return;
    int16 faded[2 * 1024];
    for (int done = 0; done < samples;) {
        int count = samples - done < 1024 ? samples - done : 1024;
        const int16 *from = pcm + done * CHANNELS;
        if (g_trace_fade_in > 0) {
            for (int i = 0; i < count; i++) {
                long left = g_trace_fade_in - i;
                float g = left > 0 ? TraceRamp(g_trace_fade_length - left, g_trace_fade_length) : 1.0f;
                for (int c = 0; c < CHANNELS; c++)
                    faded[i * CHANNELS + c] = (int16)lrintf(from[i * CHANNELS + c] * g);
            }
            g_trace_fade_in = g_trace_fade_in > count ? g_trace_fade_in - count : 0;
            from = faded;
        }
        fwrite(from, sizeof(int16) * CHANNELS, (size_t)count, f);
        done += count;
    }
    fflush(f);
}

/* `queued` bytes were never heard: take them back off, fade out what was heard before them as the
 * gain went down, and fade in what comes next. */
static void TraceDrop(long queued, int rate) {
    FILE *f = TracePcmFile();
    if (!f)
        return;
    const long frame = (long)(sizeof(int16) * CHANNELS);
    long end = ftell(f) - queued;
    end = end < 0 ? 0 : end - end % frame;
    const long fade = lround(rate / (kFramesPerSecond * kFadeStep));
    long first = end - fade * frame < 0 ? 0 : end - fade * frame;
    long count = (end - first) / frame;
    int16 *tail = (int16 *)malloc((size_t)(count > 0 ? count : 1) * (size_t)frame);
    if (tail && count > 0 && fseek(f, first, SEEK_SET) == 0 && fread(tail, (size_t)frame, (size_t)count, f) == (size_t)count) {
        for (long i = 0; i < count; i++) {
            float g = TraceRamp(count - i, count);
            for (int c = 0; c < CHANNELS; c++)
                tail[i * CHANNELS + c] = (int16)lrintf(tail[i * CHANNELS + c] * g);
        }
        fseek(f, first, SEEK_SET);
        fwrite(tail, (size_t)frame, (size_t)count, f);
    }
    free(tail);
    fflush(f);
    TraceTruncate(f, end);
    fseek(f, end, SEEK_SET);
    g_trace_fade_in = g_trace_fade_length = end > 0 ? fade : 0;
}

/* Decode until there's enough queued. While the clock is held, logical time goes back a
 * period each time it reaches the hold, so the music carries on. */
/* Development aid: with PVS_TRACE_AUDIO=1, each change of what plays: the recording, a filtered
 * stretch of it, or a loop's render, from which recording second. */
static void TraceSource(const AudioPart *p, double physical, double hold_for) {
    static int trace = -1;
    static char last[64];
    if (trace < 0)
        trace = getenv("PVS_TRACE_AUDIO") != NULL;
    if (!trace)
        return;
    char what[64] = "recording";
    if (g_filtered)
        snprintf(what, sizeof(what), "filtered");
    for (int i = 0; i < p->loop_count && g_rendered; i++) {
        if (g_rendered == &p->loops[i])
            snprintf(what, sizeof(what), "loop %d%s", i, LoopAt(p, g_logical) == &p->loops[i] ? "" : " (the scene's)");
    }
    if (g_scripted)
        strncat(what, ", scripted", sizeof(what) - strlen(what) - 1);
    if (strcmp(what, last) != 0)
        fprintf(stderr, "[audio] from %.2f: %s, %.1f s\n", g_logical, what, hold_for);
    snprintf(last, sizeof(last), "%s", what);
    (void)physical;
}

static void FillQueue(const AudioPart *p, const Loop *hold_loop, double hold_at) {
    const int rate = p->recording.sample_rate;
    while (QueuedSeconds(p) < kQueueSeconds && !(p->stop_at > 0 && g_logical >= p->stop_at)) {
        if (hold_loop && g_logical >= hold_at) {
            g_logical = round((g_logical - hold_loop->period) * rate) / rate;
            g_block_samples = 0;
        }
        if (g_block_samples <= 0) {
            double hold_for;
            const AudioPart *from;
            double physical = PhysicalMedia(p, g_logical, hold_loop, &from, &hold_for);
            if (hold_loop && g_logical + hold_for > hold_at)
                hold_for = hold_at - g_logical;
            TraceSource(p, physical, hold_for);
            if (!g_rendered && !g_filtered)
                RecordingSeek(from, rate, physical);
            /* Another source, or another place in the same one: the wave won't carry on. */
            const void *source = g_rendered ? (const void *)g_rendered : g_filtered ? (const void *)g_filtered : (const void *)from;
            const double at = g_rendered ? (double)g_rendered_at / rate : g_filtered ? (double)g_filtered_at / rate : physical;
            if (g_have_last && (source != g_source || fabs(at - g_source_end) > 1.5 / rate)) {
                g_splice_length = (int)(kSpliceSeconds * rate) < SPLICE_MOST ? (int)(kSpliceSeconds * rate) : SPLICE_MOST;
                g_splice_left = -1;  /* set from the first samples that come */
            }
            g_source = source;
            g_source_end = at;
            g_block_samples = lround(hold_for * rate);
            if (g_block_samples < 1)
                g_block_samples = 1;
        }
        int take;
        const int16 *out;
        if (g_rendered) {
            long left = g_rendered_length - g_rendered_at;
            if (left < g_block_samples)
                g_block_samples = left > 0 ? left : 0;
            if (g_block_samples <= 0)
                continue;
            take = g_block_samples < RENDERED_BLOCK_SAMPLES ? (int)g_block_samples : RENDERED_BLOCK_SAMPLES;
            out = LoopTake(g_rendered, g_rendered_at, &take);
            if (!out)
                return;
            g_rendered_at += take;
        } else if (g_filtered) {
            static int16 pcm[RENDERED_BLOCK_SAMPLES * CHANNELS];
            long left = g_filtered->samples - g_filtered_at;
            if (left < g_block_samples)
                g_block_samples = left > 0 ? left : 0;
            if (g_block_samples <= 0)
                continue;
            take = g_block_samples < RENDERED_BLOCK_SAMPLES ? (int)g_block_samples : RENDERED_BLOCK_SAMPLES;
            if (!FilteredTake(p, g_filtered, g_filtered_at, pcm, take)) {
                /* Gone from the disk: the recording as it is will do. */
                SDL_SetAtomicInt(&g_filtered->ready, 0);
                g_filtered = NULL;
                g_block_samples = 0;
                continue;
            }
            out = pcm;
            g_filtered_at += take;
        } else {
            int16 *pcm;
            take = RecordingTake(&pcm, g_block_samples < READER_READY_SAMPLES ? (int)g_block_samples : READER_READY_SAMPLES);
            if (!take)
                return;
            if (g_read_gain[0] != 1.0f || g_read_gain[1] != 1.0f) {
                for (int i = 0; i < take * CHANNELS; i++) {
                    float value = pcm[i] * g_read_gain[i % CHANNELS];
                    pcm[i] = (int16)lrintf(value > 32767.0f ? 32767.0f : value < -32768.0f ? -32768.0f : value);
                }
            }
            out = pcm;
        }
        if (g_splice_left) {
            static int16 eased[SPLICE_MOST * CHANNELS];
            if (g_splice_left < 0) {
                g_splice_left = g_splice_length;
                for (int c = 0; c < CHANNELS; c++)
                    g_splice_step[c] = (float)(g_last_out[c] - out[c]);
            }
            /* Only as many as are eased go out now; the rest of what was read waits a turn. */
            const int eased_count = take < g_splice_left ? take : g_splice_left;
            for (int i = 0; i < eased_count; i++) {
                const float share = (float)(g_splice_left - i) / (float)g_splice_length;
                for (int c = 0; c < CHANNELS; c++) {
                    const float value = out[i * CHANNELS + c] + g_splice_step[c] * share;
                    eased[i * CHANNELS + c] = (int16)lrintf(value > 32767.0f ? 32767.0f : value < -32768.0f ? -32768.0f : value);
                }
            }
            g_splice_left -= eased_count;
            SDL_PutAudioStreamData(g_stream, eased, eased_count * CHANNELS * (int)sizeof(int16));
            TracePcm(eased, eased_count);
            if (eased_count < take) {
                SDL_PutAudioStreamData(g_stream, out + eased_count * CHANNELS, (take - eased_count) * CHANNELS * (int)sizeof(int16));
                TracePcm(out + eased_count * CHANNELS, take - eased_count);
            }
        } else {
            SDL_PutAudioStreamData(g_stream, out, take * CHANNELS * (int)sizeof(int16));
            TracePcm(out, take);
        }
        for (int c = 0; c < CHANNELS; c++)
            g_last_out[c] = out[(take - 1) * CHANNELS + c];
        g_have_last = true;
        g_source_end += (double)take / rate;
        g_steady_queued += take;
        g_logical += (double)take / rate;
        g_block_samples -= take;
    }
}

static void SetGain(float target) {
    if (g_gain < target)
        g_gain = g_gain + kFadeStep < target ? g_gain + kFadeStep : target;
    else if (g_gain > target)
        g_gain = g_gain - kFadeStep > target ? g_gain - kFadeStep : target;
    SDL_SetAudioStreamGain(g_stream, g_gain * (1.0f - g_soundtrack));
}

static void Silence(void) {
    ClearQueue();
    g_positioned = false;
}

/* The clock second a scene starts at, from its script, or -1. */
static int SceneStart(int scene) {
    uint32 addr = scene > 0 ? ScriptScene(scene) : 0;
    if (!addr || *RomPtr(addr + 3) != OP_SYNC_CLOCK)
        return -1;
    const uint8 *start = RomPtr(addr + 4);
    return start[0] | start[1] << 8;
}

/* Behind the screen at the end of a part, the clock runs on and wraps round to 00:00, which
 * would start the broadcast again from the top. That scene started long after a wrapped clock. */
static bool PastTheEnd(const uint8 *ram, double clock) {
    int start = SceneStart(WramRead16(ram, WRAM_SCENE_NUMBER));
    return start >= 0 && clock + kWrappedSeconds < start;
}

/* The scene's music: of the loops that play while the scene is on, the nearest to now. The
 * broadcast doesn't always change its music with the scene, and some scenes start their loop
 * well into the player's turn; in the turn, the scene's own music plays from the start. Not the
 * opening suite, whose sections the broadcast plays in its own order before the loop. */
static const Loop *SceneLoop(const AudioPart *p, const uint8 *ram, double media) {
    int scene = WramRead16(ram, WRAM_SCENE_NUMBER);
    int start = SceneStart(scene), next = SceneStart(scene + 1);
    if (start < 0)
        return NULL;
    double from = ClockToMedia(p, start), to = next > start ? ClockToMedia(p, next) : 1e9;
    const Loop *best = NULL;
    double best_gap = 1e9;
    for (int i = 0; i < p->loop_count; i++) {
        const Loop *loop = &p->loops[i];
        if (loop->suite || loop->end <= from || loop->start >= to)
            continue;
        double gap = media < loop->start ? loop->start - media : media >= loop->end ? media - loop->end : 0;
        if (gap < best_gap) {
            best = loop;
            best_gap = gap;
        }
    }
    return best;
}

/* The music a moment plays: a loop's, or none for the recording outside any loop. */
static const Loop *MusicAt(const AudioPart *p, double media, bool scripted, const Loop *scene_loop) {
    const Loop *loop = LoopAt(p, media);
    return loop || scripted ? loop : scene_loop;
}

/* Development aid: PVS_TRACE_TURNS=1 prints each change between the player's turn, where their
 * own sounds play live, and a scripted stretch, where the recording's sounds stand in for them. */
static bool Scripted(const uint8 *ram);

static void TraceTurns(const uint8 *ram, int part, double clock, double media) {
    static int enabled = -1, last = -1, last_part = -1;
    if (enabled < 0)
        enabled = getenv("PVS_TRACE_TURNS") != NULL;
    if (!enabled)
        return;
    int players = !Scripted(ram);
    if (players != last || part != last_part)
        fprintf(stderr, "[turns] %s clock %.2f media %.2f %s\n", kPartKeys[part], clock, media, players ? "player" : "scripted");
    last = players;
    last_part = part;
}

void AudioOnFrame(const uint8 *ram, int part, bool clock_held, bool turbo) {
    if (!g_use_recording || !PartLoad(part)) {
        SoundtrackStop();
        g_soundtrack = 0;
        if (g_stream)
            SDL_ClearAudioStream(g_stream);
        g_current_part = -1;
        return;
    }
    const AudioPart *p = &g_parts[part];
    if (!OpenStream(p->recording.sample_rate))
        return;
    PartsPrepare(part);
    if (part != g_current_part) {
        g_current_part = part;
        g_positioned = false;
    }
    /* The clock's first packet says one second before the start. */
    bool started = ram[WRAM_HOUR] >= BROADCAST_HOUR && (ram[WRAM_CLOCK_FLAGS] & CLOCK_MINUTE_ROLLED);
    /* A minute is 3606 frames, so counting frames keeps this smooth across each minute. */
    double clock = (ram[WRAM_MINUTE] * FRAMES_PER_MINUTE + ram[WRAM_SECOND] * 60 + ram[WRAM_FRAME]) / kFramesPerSecond;
    double media = ClockToMedia(p, clock);
    if (started)
        TraceTurns(ram, part, clock, media);
    if (Steady()) {
        const double played = p->recording.sample_rate / kFramesPerSecond * g_steady_ratio;
        const double left = g_steady_queued > played ? g_steady_queued - played : 0;
        SDL_ClearAudioStream(g_stream);
        g_steady_queued = left;
        turbo = false;
    }
    if (!started || turbo || media < 0 || PastTheEnd(ram, clock)) {
        SoundtrackStop();
        g_soundtrack = 0;
        Silence();
        return;
    }
    if (p->stop_at > 0 && media >= p->stop_at) {
        /* What's queued can finish: the recording has faded to nothing by here. */
        g_positioned = false;
        return;
    }
    /* Who has the turn decides what plays; when that changes, decide again from here, and dip
     * through silence if the music itself changes. */
    bool scripted = !PacingPlayersTurn(ram);
    const Loop *scene_loop = scripted ? NULL : SceneLoop(p, ram, media);
    /* As a scene changes, the turn flickers for a few frames: only a change that holds counts. */
    static bool seen_scripted;
    static const Loop *seen_loop;
    static int steady;
    if (scripted != seen_scripted || scene_loop != seen_loop) {
        seen_scripted = scripted;
        seen_loop = scene_loop;
        steady = 0;
    } else if (steady < kSteadyFrames) {
        steady++;
    }
    if ((steady >= kSteadyFrames || !g_positioned) && (scripted != g_scripted || scene_loop != g_scene_loop)) {
        if (g_positioned && MusicAt(p, media, g_scripted, g_scene_loop) != MusicAt(p, media, scripted, scene_loop))
            g_dip_pending = true;
        else
            g_block_samples = 0;
        g_scripted = scripted;
        g_scene_loop = scene_loop;
    }
    const Loop *hold_loop = clock_held ? (LoopAt(p, media) ? LoopAt(p, media) : scene_loop) : NULL;
    /* A soundtrack version, once the scene's opening dialogue is over, until just before the
     * next long stretch of it or the scene moving on. A hold keeps it going. */
    static const double kSoundtrackFade = 1.5;
    const Loop *scene = hold_loop ? hold_loop : LoopAt(p, media);
    bool replace = scene && (clock_held || (media >= scene->opening_ends && media < scene->closing_starts - kSoundtrackFade));
    g_soundtrack = SoundtrackOnFrame(part, replace ? (int)(scene - p->loops) : -1);
    if (clock_held && !hold_loop) {
        /* No music to go round at this hold, so fade to quiet and pick up afterwards. */
        SetGain(0.0f);
        if (g_gain == 0.0f) {
            Silence();
            return;
        }
    } else if (!g_positioned) {
        Reposition(p, media);
        SetGain(1.0f);
    } else if (g_dip_pending) {
        SetGain(0.0f);
        if (g_gain == 0.0f) {
            if (getenv("PVS_TRACE_AUDIO"))
                fprintf(stderr, "[audio] dip at %.2f: the music changes\n", media);
            Reposition(p, media);
            g_dip_pending = false;
        }
    } else if (!clock_held) {
        double error = PlayingMedia(p) - media;
        if (fabs(error) > kResyncSeconds) {
            /* Dip through silence rather than cut, as this can be a whole loop away. */
            SetGain(0.0f);
            if (g_gain == 0.0f) {
                if (getenv("PVS_TRACE_AUDIO"))
                    fprintf(stderr, "[audio] resync at %.2f: playing %+.2f s off the clock\n", media, error);
                Reposition(p, media);
            }
        } else {
            SetGain(1.0f);
            float nudge = 0.0f;
            if (fabs(error) >= kNudgeSeconds) {
                nudge = kNudgeRatio + kNudgeMore * (float)(fabs(error) - kNudgeSeconds);
                nudge = nudge > kNudgeMost ? kNudgeMost : nudge;
            }
            g_steady_ratio = error > 0 ? 1.0f - nudge : 1.0f + nudge;
            SDL_SetAudioStreamFrequencyRatio(g_stream, g_steady_ratio);
        }
    } else {
        SetGain(1.0f);
    }
    SDL_SetAudioStreamGain(g_stream, g_gain * (1.0f - g_soundtrack));
    FillQueue(p, hold_loop, media);
    /* Development aid: PVS_TRACE_AUDIO=1 shows how closely playback follows the clock. */
    static int trace = -1, frames;
    if (trace < 0)
        trace = getenv("PVS_TRACE_AUDIO") != NULL;
    if (trace && frames++ % 600 == 0)
        fprintf(stderr, "[audio] clock %.2f wants media %.2f, playing %.2f, queue %.3f\n", clock, media,
                PlayingMedia(p), QueuedSeconds(p));
}

/* Where the recording is by the clock in WRAM, or a long way off if it isn't playing. */
static double CurrentMedia(const uint8 *ram) {
    if (g_current_part < 0)
        return 1e9;
    return ClockToMedia(&g_parts[g_current_part],
                        (ram[WRAM_MINUTE] * FRAMES_PER_MINUTE + ram[WRAM_SECOND] * 60 + ram[WRAM_FRAME]) / kFramesPerSecond);
}

static bool RecordingIsLive(const uint8 *ram) {
    if (g_current_part < 0)
        return false;
    const AudioPart *p = &g_parts[g_current_part];
    return p->live_from <= 0 || CurrentMedia(ram) < p->live_from;
}

/* The recording is playing a stretch where the game runs its script: what's on it is the game's own. */
static bool Scripted(const uint8 *ram) { return RecordingIsLive(ram) && !PacingPlayersTurn(ram); }

/* Whether the cleaning has been over the recording here, so that what it takes off is off. */
static bool CleanedAt(const AudioPart *p, double media) {
    const long at = lround(media * p->recording.sample_rate);
    for (int i = 0; i < p->filtered_count; i++) {
        const Filtered *f = &p->filtered[i];
        if (at >= f->first && at < f->first + f->samples)
            return SDL_GetAtomicInt((SDL_AtomicInt *)&f->ready) != 0;
    }
    return false;
}

/* Whether a sound the game asks for in a scripted stretch is still on the recording there, which
 * then stands in for it. Once the stretch is rendered, the sounds the cleaning takes off are off,
 * and the game makes them itself: the text sounds and the cursor's blips, and with the part's cues
 * every short sound and every tracked one, the alarm and the jingles among them. */
static bool StillRecorded(const uint8 *ram, const char *name) {
    const AudioPart *p = &g_parts[g_current_part];
    const CleanSounds *set = &g_sounds[g_current_part];
    double unused = 1e9;
    if (MusicGoesOn(p, CurrentMedia(ram), &unused))
        return false;
    if (!CleanedAt(p, CurrentMedia(ram)))
        return true;
    if (p->cue_count && (CleanWideOf(set, name) || CleanTrackedOf(set, name)))
        return false;
    for (int i = 0; i < set->count; i++) {
        if (strcmp(set->sounds[i].name, name) == 0)
            return !CleanTakesOffInRuns(&set->sounds[i]);
    }
    return true;
}

bool AudioRecordingCoversMusic(const uint8 *ram, int music) {
    char name[8];
    snprintf(name, sizeof(name), "m%02d", music & 0xFF);
    return Scripted(ram) && StillRecorded(ram, name);
}

bool AudioTraceMedia(const uint8 *ram, double *media) {
    *media = CurrentMedia(ram);
    return Scripted(ram);
}

bool AudioRecordingCoversEffect(const uint8 *ram, int sound) {
    char name[8];
    snprintf(name, sizeof(name), "e%02d", sound & 0xFF);
    return Scripted(ram) && StillRecorded(ram, name);
}

void AudioSetSource(const char *source) { g_use_recording = strcmp(source, "rom") != 0; }

void AudioShutdown(void) {
    SoundtrackShutdown();
    FilesClose();
    if (g_stream)
        SDL_DestroyAudioStream(g_stream);
    g_stream = NULL;
}
