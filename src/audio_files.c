/* Where the broadcast's sound comes from on the PC: the player's recordings, and the clean renders of
 * their loops and stretches, which a background thread makes and keeps beside them. */
#include "audio.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_parts.h"

enum { RENDER_VERSION = 10 };

static const double kFilteredMargin = 2.0;   /* of the recording either side, for the filter to judge by */
static const double kFilteredEdge = 0.02;    /* to cross from the recording as it is, and back */

static char g_audio_dir[1024] = "audio";
static Reader g_reader;
static FILE *g_filtered_file;
static const Filtered *g_filtered_open;  /* which one that file is */
static long g_filtered_position;         /* and where in it the next read is */
static int g_first_to_render;
static SDL_Thread *g_render_thread;
static SDL_AtomicInt g_render_stop;

void AudioSetDirectory(const char *audio_dir) { snprintf(g_audio_dir, sizeof(g_audio_dir), "%s", audio_dir); }

static bool Cleans(const Loop *loop) {
    return loop->clean.runs || loop->clean.filter || loop->clean.long_sounds || loop->clean.copy_count || loop->clean.bar_count;
}

bool PartLoad(int part) {
    AudioPart *p = &g_parts[part];
    if (p->loaded || p->missing)
        return p->loaded;
    p->missing = true;
    char path[1200];
    snprintf(path, sizeof(path), "%s/%s.mp3", g_audio_dir, kPartKeys[part]);
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    fclose(f);
    if (!CuesRead(part, p) || !RecordingLoad(&p->recording, path))
        return false;
    for (int i = 0; i < p->filtered_count; i++) {
        Filtered *f = &p->filtered[i];
        f->first = lround(f->from * p->recording.sample_rate);
        f->samples = lround(f->to * p->recording.sample_rate) - f->first;
    }
    p->missing = false;
    p->loaded = true;
    fprintf(stderr, "[audio] %s: %d frames at %d Hz\n", kPartKeys[part], p->recording.frame_count, p->recording.sample_rate);
    return true;
}

void RecordingSeek(const AudioPart *from, int rate, double media) { ReaderSeek(&g_reader, &from->recording, rate, media); }
int RecordingTake(int16 **pcm, int most) { return ReaderRead(&g_reader, pcm, most); }
void RecordingForget(void) { ReaderReset(&g_reader); }

bool LoopReady(const Loop *loop) { return SDL_GetAtomicPointer((void **)&loop->rendered) != NULL; }

const int16 *LoopTake(const Loop *loop, long at, int *count) {
    (void)count;  /* it's all in memory */
    return (const int16 *)SDL_GetAtomicPointer((void **)&loop->rendered) + at * CHANNELS;
}

/* A render on disk starts with this. */
typedef struct RenderedHeader {
    char magic[4];
    uint32 key, samples, rate;
} RenderedHeader;

static void FilteredPath(int part, int index, char *path, size_t size) {
    snprintf(path, size, "%s/loops/%s_f%d.pcm", g_audio_dir, kPartKeys[part], index);
}

static void CloseFiltered(void) {
    if (g_filtered_file)
        fclose(g_filtered_file);
    g_filtered_file = NULL;
    g_filtered_open = NULL;
}

/* `count` samples of a filtered stretch's render, from `at` samples in. */
bool FilteredTake(const AudioPart *p, const Filtered *f, long at, int16 *out, int count) {
    if (g_filtered_open != f) {
        CloseFiltered();
        char path[1200];
        FilteredPath((int)(p - g_parts), (int)(f - p->filtered), path, sizeof(path));
        g_filtered_file = fopen(path, "rb");
        if (!g_filtered_file)
            return false;
        g_filtered_open = f;
        g_filtered_position = -1;
    }
    if (g_filtered_position != at) {
        long offset = (long)sizeof(RenderedHeader) + at * (long)(CHANNELS * sizeof(int16));
        if (fseek(g_filtered_file, offset, SEEK_SET) != 0) {
            CloseFiltered();
            return false;
        }
    }
    if (fread(out, sizeof(int16) * CHANNELS, (size_t)count, g_filtered_file) != (size_t)count) {
        CloseFiltered();
        return false;
    }
    g_filtered_position = at + count;
    return true;
}

/* ---- the background render -------------------------------------------------------- */

static uint32 HashBytes(uint32 hash, const void *bytes, size_t size) {
    const uint8 *at = (const uint8 *)bytes;
    for (size_t i = 0; i < size; i++)
        hash = (hash ^ at[i]) * 16777619u;
    return hash;
}

/* `tracked` for a render that takes cued sounds off by their tracks: a scripted stretch's. */
static uint32 HashSounds(uint32 hash, const CleanSounds *set, bool tracked) {
    for (int i = 0; set && i < set->count + set->long_count; i++) {
        const CleanSound *sound = i < set->count ? &set->sounds[i] : &set->longs[i - set->count];
        hash = HashBytes(hash, sound->name, strlen(sound->name));
        hash = HashBytes(hash, &sound->core, sizeof(sound->core));
        hash = HashBytes(hash, &sound->typing, sizeof(sound->typing));
        hash = HashBytes(hash, sound->hz, sizeof(float) * (size_t)sound->count);
        hash = HashBytes(hash, sound->db, sizeof(float) * (size_t)sound->count);
    }
    for (int i = 0; set && i < set->wide_count; i++) {
        const CleanWide *wide = &set->wides[i];
        hash = HashBytes(hash, wide->name, strlen(wide->name));
        hash = HashBytes(hash, &wide->ring, sizeof(wide->ring));
        hash = HashBytes(hash, wide->hz, sizeof(float) * (size_t)wide->count);
        hash = HashBytes(hash, wide->db, sizeof(float) * (size_t)wide->count);
    }
    for (int i = 0; set && tracked && i < set->tracked_count; i++) {
        const CleanTracked *tracked = &set->tracked[i];
        hash = HashBytes(hash, tracked->name, strlen(tracked->name));
        hash = HashBytes(hash, tracked->tracks, sizeof(CleanTrack) * (size_t)tracked->count);
    }
    return hash;
}

/* Changes whenever the numbers behind a render do, so an old file isn't used. */
static uint32 LoopKey(const AudioPart *p, const Loop *loop) {
    uint32 hash = 2166136261u;
    const int version = RENDER_VERSION;
    hash = HashBytes(hash, &version, sizeof(version));
    hash = HashBytes(hash, &p->recording.sample_rate, sizeof(int));
    hash = HashBytes(hash, &loop->period, sizeof(double));
    if (loop->fade > 0)
        hash = HashBytes(hash, &loop->fade, sizeof(double));
    for (int i = 0; i < loop->patch_count; i++) {
        const RenderPatch *patch = &loop->patches[i];
        hash = HashBytes(hash, &patch->from, sizeof(double));
        hash = HashBytes(hash, &patch->to, sizeof(double));
        hash = HashBytes(hash, patch->lines, sizeof(float) * (size_t)patch->line_count);
    }
    for (int i = 0; i < loop->take_count; i++) {
        const Take *take = &loop->takes[i];
        hash = HashBytes(hash, &take->phase, sizeof(double));
        hash = HashBytes(hash, &take->source, sizeof(double));
        hash = HashBytes(hash, &take->part, sizeof(int));
        hash = HashBytes(hash, take->gain, sizeof(take->gain));
    }
    for (int part = 0; part < PART_COUNT; part++) {
        if (loop->has_tone[part]) {
            hash = HashBytes(hash, &part, sizeof(part));
            hash = HashBytes(hash, loop->tone[part], sizeof(loop->tone[part]));
        }
    }
    for (int i = 0; i < loop->as_is_count; i++)
        hash = HashBytes(hash, &loop->as_is[i], sizeof(RenderRange));
    for (int i = 0; i < loop->borrow_count; i++)
        hash = HashBytes(hash, &loop->borrows[i], sizeof(RenderBorrow));
    if (Cleans(loop)) {
        const CleanPlan *clean = &loop->clean;
        hash = HashBytes(hash, &clean->runs, sizeof(clean->runs));
        hash = HashBytes(hash, &clean->runs_lower, sizeof(clean->runs_lower));
        hash = HashBytes(hash, clean->own, sizeof(double) * (size_t)clean->own_count);
        for (int i = 0; i < clean->cue_count; i++) {
            hash = HashBytes(hash, clean->cues[i].name, strlen(clean->cues[i].name));
            hash = HashBytes(hash, &clean->cues[i].at, sizeof(double));
        }
        hash = HashBytes(hash, &clean->filter, sizeof(clean->filter));
        hash = HashBytes(hash, &clean->long_sounds, sizeof(clean->long_sounds));
        hash = HashBytes(hash, clean->copies, sizeof(double) * (size_t)clean->copy_count);
        if (clean->copy_count && clean->runs)
            hash = HashBytes(hash, "runs first", 10);
        for (int i = 0; i < clean->copy_count; i++) {
            if (clean->copy_bass[i])
                hash = HashBytes(hash, &i, sizeof(i));
        }
        hash = HashBytes(hash, clean->bars, sizeof(double) * (size_t)clean->bar_count);
        if (clean->runs || clean->filter || clean->long_sounds)
            hash = HashSounds(hash, clean->sounds, false);
    }
    for (int i = 0; i < loop->pass_count; i++) {
        const RenderPass *pass = &loop->passes[i];
        hash = HashBytes(hash, &pass->from->frame_count, sizeof(int));
        hash = HashBytes(hash, pass->gain, sizeof(pass->gain));
        hash = HashBytes(hash, pass->segments, sizeof(RenderSegment) * (size_t)pass->segment_count);
    }
    return hash;
}

/* Whether a cue is in a piece or the margin rendered with it. */
static bool CueNear(const AudioPart *p, const Filtered *f, const CleanCue *cue) {
    const int rate = p->recording.sample_rate;
    return cue->at * rate >= f->first - kFilteredMargin * rate && cue->at * rate < f->first + f->samples + kFilteredMargin * rate;
}

static uint32 FilteredKey(const AudioPart *p, const Filtered *f) {
    uint32 hash = 2166136261u;
    const int version = RENDER_VERSION;
    const double margin = kFilteredMargin, edge = kFilteredEdge;
    const int64_t first = f->first, samples = f->samples;  /* the same size everywhere, unlike long */
    hash = HashBytes(hash, "filter", 6);
    hash = HashBytes(hash, &version, sizeof(version));
    hash = HashBytes(hash, &p->recording.sample_rate, sizeof(int));
    hash = HashBytes(hash, &p->recording.frame_count, sizeof(int));
    hash = HashBytes(hash, &first, sizeof(first));
    hash = HashBytes(hash, &samples, sizeof(samples));
    hash = HashBytes(hash, &f->opens, sizeof(f->opens));
    hash = HashBytes(hash, &f->closes, sizeof(f->closes));
    hash = HashBytes(hash, &f->scripted, sizeof(f->scripted));
    if (f->scripted)
        hash = HashBytes(hash, "seeded, runs then tracks, by each", 33);
    hash = HashBytes(hash, &margin, sizeof(margin));
    hash = HashBytes(hash, &edge, sizeof(edge));
    for (int i = 0; i < p->cue_count; i++) {
        if (CueNear(p, f, &p->cues[i])) {
            hash = HashBytes(hash, p->cues[i].name, strlen(p->cues[i].name));
            hash = HashBytes(hash, &p->cues[i].at, sizeof(double));
        }
    }
    return HashSounds(hash, &g_sounds[p - g_parts], f->scripted);
}

static bool ReadHeader(FILE *f, uint32 key, long samples, int rate) {
    RenderedHeader header;
    return fread(&header, sizeof(header), 1, f) == 1 && memcmp(header.magic, "PVSL", 4) == 0 && header.key == key &&
           header.samples == (uint32)samples && header.rate == (uint32)rate;
}

/* A filtered stretch's render is there and up to date. It isn't read until it plays. */
static bool HaveFiltered(const char *path, uint32 key, long samples, int rate) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    bool ok = ReadHeader(f, key, samples, rate) && fseek(f, 0, SEEK_END) == 0 &&
              ftell(f) == (long)sizeof(RenderedHeader) + samples * (long)(CHANNELS * sizeof(int16));
    fclose(f);
    return ok;
}

static int16 *LoadRendered(const char *path, uint32 key, long samples, int rate) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    int16 *pcm = NULL;
    if (ReadHeader(f, key, samples, rate)) {
        size_t size = (size_t)(samples * CHANNELS) * sizeof(int16);
        pcm = (int16 *)malloc(size);
        if (pcm && fread(pcm, 1, size, f) != size) {
            free(pcm);
            pcm = NULL;
        }
    }
    fclose(f);
    return pcm;
}

static void SaveRendered(const char *path, const int16 *pcm, uint32 key, long samples, int rate) {
    char temporary[1300];
    snprintf(temporary, sizeof(temporary), "%s.tmp", path);
    FILE *f = fopen(temporary, "wb");
    if (!f)
        return;
    RenderedHeader header = {{'P', 'V', 'S', 'L'}, key, (uint32)samples, (uint32)rate};
    bool wrote = fwrite(&header, sizeof(header), 1, f) == 1 &&
                 (!samples || fwrite(pcm, sizeof(int16) * CHANNELS, (size_t)samples, f) == (size_t)samples);
    fclose(f);
    if (wrote)
        SDL_RenamePath(temporary, path);
    else
        SDL_RemovePath(temporary);
}

static bool RenderStopping(void) { return SDL_GetAtomicInt(&g_render_stop) != 0; }

static int16 *RenderLoop(const AudioPart *p, const Loop *loop, long samples) {
    int rate = p->recording.sample_rate;
    /* It's the same render or none: without a recording, the takes are still fine. */
    for (int i = 0; i < loop->pass_count; i++) {
        if (!loop->passes[i].from->frame_count)
            return NULL;
    }
    RenderTake *takes = (RenderTake *)malloc(sizeof(RenderTake) * (size_t)loop->take_count);
    if (!takes)
        return NULL;
    bool have_all = true;
    for (int i = 0; i < loop->take_count; i++) {
        const Take *take = &loop->takes[i];
        const AudioPart *from = take->part >= 0 ? &g_parts[take->part] : p;
        have_all = have_all && from->loaded;
        const float *tone = take->part >= 0 && loop->has_tone[take->part] ? loop->tone[take->part] : NULL;
        takes[i] = (RenderTake){take->phase, take->length, take->source, &from->recording, {take->gain[0], take->gain[1]}, tone};
    }
    RenderPlan plan = {rate, samples, takes, loop->take_count, loop->passes, loop->pass_count, loop->fade,
                       loop->patches, loop->patch_count, loop->as_is, loop->as_is_count, Cleans(loop) ? &loop->clean : NULL,
                       loop->borrows, loop->borrow_count};
    int16 *pcm = have_all ? LoopRender(&plan, RenderStopping) : NULL;
    free(takes);
    return pcm;
}

/* A filtered stretch: the recording from a little before it to a little after, with the original
 * player's sounds taken off, keeping only the stretch. Where the stretch starts and ends, rather
 * than where it's only cut into pieces, it crosses from the recording as it is and back. */
/* The stretch cleaned, or NULL with *as_it_is set if the cleaning found nothing to change. A scripted
 * stretch has voices in it, and the game's own sounds: only runs of typing and the cursor's blips
 * come off, which the game makes itself there (AudioRecordingCoversEffect). That stage leaves a voice
 * alone; the filter and the long sounds don't always. */
static int16 *RenderFiltered(const AudioPart *p, const Filtered *f, bool *as_it_is) {
    const int rate = p->recording.sample_rate;
    const long margin = lround(kFilteredMargin * rate), edge = lround(kFilteredEdge * rate);
    const long lead = f->first < margin ? f->first : margin, total = lead + f->samples + margin;
    int16 *raw = (int16 *)malloc((size_t)(total * CHANNELS) * sizeof(int16));
    float *audio = (float *)malloc((size_t)(total * CHANNELS) * sizeof(float));
    Reader *reader = (Reader *)malloc(sizeof(Reader));
    int16 *result = NULL;
    CleanCue *cues = NULL;
    int cue_count = 0;
    if (!raw || !audio || !reader || f->samples <= 2 * edge)
        goto done;
    ReaderReset(reader);
    ReaderSeek(reader, &p->recording, rate, (double)(f->first - lead) / rate);
    for (long done = 0; done < total;) {
        int16 *pcm;
        int got = ReaderRead(reader, &pcm, total - done > READER_READY_SAMPLES ? READER_READY_SAMPLES : (int)(total - done));
        if (!got) {
            memset(raw + done * CHANNELS, 0, (size_t)((total - done) * CHANNELS) * sizeof(int16));
            break;
        }
        memcpy(raw + done * CHANNELS, pcm, (size_t)(got * CHANNELS) * sizeof(int16));
        done += got;
    }
    for (long n = 0; n < total * CHANNELS; n++)
        audio[n] = raw[n] / 32768.0f;
    /* Speech is left out of a filtered stretch, so the lower bar is safe there. A scripted one has
     * voices: there it counts only in runs that are surely typing. */
    CleanPlan plan = {.runs = true, .runs_lower = true, .runs_seeded = f->scripted, .filter = !f->scripted,
                      .long_sounds = !f->scripted, .sounds = &g_sounds[p - g_parts]};
    /* What the game is known to sound here, in seconds from where this audio starts. */
    for (int i = 0; i < p->cue_count; i++)
        cue_count += CueNear(p, f, &p->cues[i]);
    cues = cue_count ? (CleanCue *)malloc(sizeof(CleanCue) * (size_t)cue_count) : NULL;
    for (int i = 0; cues && i < p->cue_count; i++) {
        if (CueNear(p, f, &p->cues[i])) {
            cues[plan.cue_count] = p->cues[i];
            cues[plan.cue_count++].at -= (double)(f->first - lead) / rate;
        }
    }
    plan.cues = cues;
    if (!CleanStretch(&plan, audio, total, rate, RenderStopping))
        goto done;
    bool changed = false;
    for (long n = lead * CHANNELS; n < (lead + f->samples) * CHANNELS && !changed; n++)
        changed = lrintf(audio[n] * 32768.0f) != raw[n];
    if (!changed) {
        *as_it_is = true;
        goto done;
    }
    result = (int16 *)malloc((size_t)(f->samples * CHANNELS) * sizeof(int16));
    for (long n = 0; result && n < f->samples; n++) {
        float mix = 1.0f;
        if (f->opens && n < edge)
            mix = (float)n / (float)edge;
        if (f->closes && f->samples - 1 - n < edge)
            mix = fminf(mix, (float)(f->samples - 1 - n) / (float)edge);
        for (int c = 0; c < CHANNELS; c++) {
            const long at = (lead + n) * CHANNELS + c;
            float value = (audio[at] * mix + raw[at] / 32768.0f * (1.0f - mix)) * 32768.0f;
            result[n * CHANNELS + c] = (int16)lrintf(value > 32767.0f ? 32767.0f : value < -32768.0f ? -32768.0f : value);
        }
    }
done:
    free(raw);
    free(audio);
    free(reader);
    free(cues);
    return result;
}

static bool RendersLoop(const Loop *loop) { return loop->take_count && (loop->pass_count >= 2 || loop->fade > 0); }

static void LoopPath(int part, int index, char *path, size_t size) {
    snprintf(path, size, "%s/loops/%s_%d.pcm", g_audio_dir, kPartKeys[part], index);
}

/* A loop's render from the disk, or else made now if `make`. True once it's in place. */
static bool PrepareLoop(int part, int index, bool make) {
    const AudioPart *p = &g_parts[part];
    Loop *loop = (Loop *)&p->loops[index];
    if (SDL_GetAtomicPointer((void **)&loop->rendered))
        return true;
    const int rate = p->recording.sample_rate;
    const long samples = lround(loop->period * rate);
    const uint32 key = LoopKey(p, loop);
    char path[1200];
    LoopPath(part, index, path, sizeof(path));
    int16 *pcm = LoadRendered(path, key, samples, rate);
    if (!pcm && make) {
        Uint64 began = SDL_GetTicks();
        pcm = RenderLoop(p, loop, samples);
        if (pcm) {
            SaveRendered(path, pcm, key, samples, rate);
            fprintf(stderr, "[audio] rendered %s loop %d in %.1f s\n", kPartKeys[part], index, (SDL_GetTicks() - began) / 1000.0);
        }
    }
    if (pcm)
        SDL_SetAtomicPointer(&loop->rendered, pcm);
    return pcm != NULL;
}

/* The same for a filtered stretch, which stays on the disk. */
static bool PrepareFiltered(int part, int index, bool make) {
    AudioPart *p = &g_parts[part];
    Filtered *f = &p->filtered[index];
    if (SDL_GetAtomicInt(&f->ready))
        return true;
    const int rate = p->recording.sample_rate;
    const uint32 key = FilteredKey(p, f);
    char path[1200];
    FilteredPath(part, index, path, sizeof(path));
    /* A render with nothing in it says the cleaning found nothing: the recording plays as it is. */
    int have = HaveFiltered(path, key, f->samples, rate) ? FILTERED_RENDERED : HaveFiltered(path, key, 0, rate) ? FILTERED_AS_IT_IS : 0;
    if (!have && make) {
        Uint64 began = SDL_GetTicks();
        bool as_it_is = false;
        int16 *pcm = RenderFiltered(p, f, &as_it_is);
        if (pcm || as_it_is) {
            const long samples = pcm ? f->samples : 0;
            SaveRendered(path, pcm, key, samples, rate);
            free(pcm);
            have = !HaveFiltered(path, key, samples, rate) ? 0 : pcm ? FILTERED_RENDERED : FILTERED_AS_IT_IS;
            fprintf(stderr, "[audio] %s %s %.1f-%.1f in %.1f s%s\n", f->scripted ? "scripted" : "filtered", kPartKeys[part], f->from,
                    f->to, (SDL_GetTicks() - began) / 1000.0, as_it_is ? ": nothing found" : "");
        }
    }
    if (have)
        SDL_SetAtomicInt(&f->ready, have);
    return have != 0;
}

/* Reads only what doesn't change once loaded, and hands each result over atomically. First
 * whatever's on the disk already, then the rest, from the part being played, in the order
 * they're heard. */
static int SDLCALL RenderThread(void *unused) {
    (void)unused;
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_LOW);
    char folder[1100];
    snprintf(folder, sizeof(folder), "%s/loops", g_audio_dir);
    SDL_CreateDirectory(folder);
    for (int make = 0; make < 2; make++) {
        for (int step = 0; step < PART_COUNT; step++) {
            const int part = (g_first_to_render + step) % PART_COUNT;
            const AudioPart *p = &g_parts[part];
            if (!p->loaded)
                continue;
            int loop = 0, filtered = 0;
            while (!RenderStopping()) {
                while (loop < p->loop_count && !RendersLoop(&p->loops[loop]))
                    loop++;
                bool loops_left = loop < p->loop_count, filtered_left = filtered < p->filtered_count;
                if (!loops_left && !filtered_left)
                    break;
                if (loops_left && (!filtered_left || p->loops[loop].start <= p->filtered[filtered].from))
                    PrepareLoop(part, loop++, make);
                else
                    PrepareFiltered(part, filtered++, make);
            }
        }
    }
    return 0;
}

void PartsPrepare(int part) {
    static bool started;
    if (started)
        return;
    started = true;
    g_first_to_render = part;
    for (int part = 0; part < PART_COUNT; part++)
        PartLoad(part);
    g_render_thread = SDL_CreateThread(RenderThread, "loop render", NULL);
    /* Development aid: PVS_RENDER_ONLY=1 renders whatever's missing, then exits. */
    if (getenv("PVS_RENDER_ONLY")) {
        SDL_WaitThread(g_render_thread, NULL);
        exit(0);
    }
}

void PartsFinish(void) {
    PartsPrepare(0);
    if (g_render_thread)
        SDL_WaitThread(g_render_thread, NULL);
    g_render_thread = NULL;
}

void FilesClose(void) {
    SDL_SetAtomicInt(&g_render_stop, 1);
    if (g_render_thread)
        SDL_WaitThread(g_render_thread, NULL);
    g_render_thread = NULL;
    CloseFiltered();
}
