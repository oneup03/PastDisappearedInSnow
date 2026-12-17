/* Where the broadcast's sound comes from on the 3DS: the files the PC version exports, with all the
 * cleaning done. See src/export_3ds.c for what they are, and src/audio_parts.h for what's here in
 * place of src/audio_files.c.
 *
 * They're QOA: frames of 5,120 samples, each of which can be decoded by itself. A few of a file's are
 * read at once, ahead of being needed, and what isn't here yet is asked for again next frame: there's
 * a fifth of a second in hand. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "audio.h"
#include "audio_pack.h"
#include "audio_parts.h"
#include "host_paths.h"
#include "read_ahead.h"

#define QOA_IMPLEMENTATION
#define QOA_NO_STDIO
#include "qoa.h"

enum {
    RATE = 32000,
    HEADER = 8,
    FRAME_BYTES = QOA_FRAME_SIZE(CHANNELS, QOA_SLICES_PER_FRAME),
    CHUNK_FRAMES = 4,    /* 0.64 s */
    CHUNK_BYTES = FRAME_BYTES * CHUNK_FRAMES,
    CHUNKS = 12,
    DECODED = 4,
    MAX_FILES = MAX_LOOPS + 1,
};

typedef struct PackFile {
    FILE *file;
    long samples;
} PackFile;

typedef struct Chunk {
    const PackFile *of;
    long number;
    uint32 used;
    bool reading;
    ReadJob job;
    uint8 bytes[CHUNK_BYTES];
} Chunk;

typedef struct Decoded {
    const PackFile *of;
    long frame;
    uint32 used;
    int samples;
    int16 pcm[QOA_FRAME_LEN * CHANNELS];
} Decoded;

static PackFile g_recording, g_loops[MAX_LOOPS];
static int g_part = -1;
static Chunk g_chunks[CHUNKS];
static Decoded g_decoded[DECODED];
static uint32 g_clock;  /* goes up with each use, to find what's been idle longest */
static long g_at;       /* where in the recording is next, or -1 */

void AudioSetDirectory(const char *dir) { (void)dir; }

/* How long a file of so many samples is. */
static long QoaSize(long samples) {
    const long last = samples % QOA_FRAME_LEN, slices = (last + QOA_SLICE_LEN - 1) / QOA_SLICE_LEN;
    return HEADER + samples / QOA_FRAME_LEN * FRAME_BYTES + (last ? (long)QOA_FRAME_SIZE(CHANNELS, slices) : 0);
}

static bool Open(PackFile *f, const char *leaf) {
    char path[300];
    unsigned char bytes[HEADER * 2];
    qoa_desc qoa;
    snesrecomp_exe_dir_path(leaf, path, sizeof(path));
    f->file = fopen(path, "rb");
    if (!f->file)
        return false;
    setvbuf(f->file, NULL, _IONBF, 0);  /* whole chunks are read at a time */
    if (fread(bytes, 1, sizeof(bytes), f->file) == sizeof(bytes) && qoa_decode_header(bytes, sizeof(bytes), &qoa) &&
        qoa.channels == CHANNELS && qoa.samplerate == RATE) {
        f->samples = (long)qoa.samples;
        if (fseek(f->file, 0, SEEK_END) == 0 && ftell(f->file) == QoaSize(f->samples))
            return true;
    }
    fprintf(stderr, "[audio] %s isn't as it should be: copy it again\n", leaf);
    fclose(f->file);
    f->file = NULL;
    return false;
}

static void Finish(Chunk *chunk) {
    if (chunk->reading && ReadJobDone(&chunk->job))
        chunk->reading = false;
}

static void CloseFiles(void) {
    for (int i = 0; i < CHUNKS; i++) {
        while (g_chunks[i].reading)  /* at most the one under way */
            Finish(&g_chunks[i]);
        g_chunks[i].of = NULL;
    }
    for (int i = 0; i < DECODED; i++)
        g_decoded[i].of = NULL;
    for (int i = -1; i < MAX_LOOPS; i++) {
        PackFile *f = i < 0 ? &g_recording : &g_loops[i];
        if (f->file)
            fclose(f->file);
        f->file = NULL;
    }
    g_at = -1;
}

/* A chunk of a file, or NULL after asking for it. */
static Chunk *GetChunk(const PackFile *f, long number) {
    Chunk *oldest = NULL;
    for (int i = 0; i < CHUNKS; i++) {
        Chunk *chunk = &g_chunks[i];
        Finish(chunk);
        if (chunk->of == f && chunk->number == number) {
            chunk->used = ++g_clock;
            return chunk->reading ? NULL : chunk;
        }
        if (!chunk->reading && (!oldest || (int32)(chunk->used - oldest->used) < 0))
            oldest = chunk;
    }
    if (oldest) {
        oldest->of = f;
        oldest->number = number;
        oldest->used = ++g_clock;
        oldest->reading = true;
        oldest->job = (ReadJob){.file = f->file, .at = HEADER + number * CHUNK_BYTES, .size = CHUNK_BYTES, .to = oldest->bytes};
        ReadJobStart(&oldest->job);
        Finish(oldest);
    }
    return oldest && !oldest->reading ? oldest : NULL;
}

/* Up to *count samples from `at`, or NULL if they aren't here yet. `round` for a file that's followed by its
 * own start. */
static int16 *Samples(const PackFile *f, long at, int *count, bool round) {
    const long frame = at / QOA_FRAME_LEN, chunk_number = frame / CHUNK_FRAMES;
    const long last_chunk = (f->samples - 1) / QOA_FRAME_LEN / CHUNK_FRAMES;
    if (!f->file || at < 0 || at >= f->samples)
        return NULL;
    Decoded *decoded = NULL, *oldest = &g_decoded[0];
    for (int i = 0; i < DECODED && !decoded; i++) {
        Decoded *d = &g_decoded[i];
        if (d->of == f && d->frame == frame)
            decoded = d;
        else if ((int32)(d->used - oldest->used) < 0)
            oldest = d;
    }
    if (!decoded) {
        Chunk *chunk = GetChunk(f, chunk_number);
        if (chunk) {
            const int offset = (int)(frame % CHUNK_FRAMES) * FRAME_BYTES;
            unsigned samples = 0;
            qoa_desc qoa = {.channels = CHANNELS, .samplerate = RATE, .samples = (unsigned)f->samples};
            oldest->of = NULL;
            if (offset < chunk->job.got)
                qoa_decode_frame(chunk->bytes + offset, (unsigned)(chunk->job.got - offset), &qoa, oldest->pcm, &samples);
            if (samples) {
                decoded = oldest;
                decoded->of = f;
                decoded->frame = frame;
                decoded->samples = (int)samples;
            }
        }
        /* The next, so that it's here in time. */
        if (chunk_number < last_chunk || round)
            GetChunk(f, chunk_number < last_chunk ? chunk_number + 1 : 0);
    }
    const int in = (int)(at % QOA_FRAME_LEN);
    if (!decoded || in >= decoded->samples)
        return NULL;
    decoded->used = ++g_clock;
    *count = decoded->samples - in < *count ? decoded->samples - in : *count;
    return decoded->pcm + in * CHANNELS;
}

/* ---- as in src/audio_parts.h ---------------------------------------------------- */

/* One part at a time is open. The cue files stay read. */
bool PartLoad(int part) {
    static bool read[PART_COUNT];
    AudioPart *p = &g_parts[part];
    if (part == g_part)
        return p->loaded;
    CloseFiles();
    if (g_part >= 0)
        g_parts[g_part].loaded = false;
    g_part = part;
    char leaf[64];
    snprintf(leaf, sizeof(leaf), "audio/%s.qoa", kPartKeys[part]);
    if (!Open(&g_recording, leaf) || !(read[part] || CuesRead(part, p)))
        return false;
    read[part] = true;
    p->recording.sample_rate = RATE;
    for (int i = 0; i < p->loop_count; i++) {
        snprintf(leaf, sizeof(leaf), "audio/%s_loop%d.qoa", kPartKeys[part], i);
        Open(&g_loops[i], leaf);
    }
    /* All that the cleaning takes off is off the recording already. */
    for (int i = 0; i < p->filtered_count; i++) {
        Filtered *f = &p->filtered[i];
        f->first = lround(f->from * RATE);
        f->samples = lround(f->to * RATE) - f->first;
        SDL_SetAtomicInt(&f->ready, FILTERED_AS_IT_IS);
    }
    p->loaded = true;
    return true;
}

void AudioPackLoad(int part) { PartLoad(part); }
void PartsPrepare(int part) { (void)part; }

void RecordingSeek(const AudioPart *from, int rate, double media) {
    (void)from;
    g_at = lround(media * rate);
}

int RecordingTake(int16 **pcm, int most) {
    if (g_at < 0)
        return 0;
    *pcm = Samples(&g_recording, g_at, &most, false);
    if (!*pcm)
        return 0;
    g_at += most;
    return most;
}

void RecordingForget(void) { g_at = -1; }

static PackFile *LoopFile(const Loop *loop) { return g_part >= 0 ? &g_loops[loop - g_parts[g_part].loops] : NULL; }

bool LoopReady(const Loop *loop) { return LoopFile(loop)->file != NULL; }
const int16 *LoopTake(const Loop *loop, long at, int *count) { return Samples(LoopFile(loop), at, count, true); }

bool FilteredTake(const AudioPart *p, const Filtered *f, long at, int16 *out, int count) {
    (void)p, (void)f, (void)at, (void)out, (void)count;
    return false;
}

void FilesClose(void) {
    CloseFiles();
    if (g_part >= 0)
        g_parts[g_part].loaded = false;
    g_part = -1;
}
