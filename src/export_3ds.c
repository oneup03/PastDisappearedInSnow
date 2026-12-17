/* The player's game for the 3DS version, as a folder to copy to the SD card.
 *
 * The 3DS can't do what the PC does with the recordings: clean them, and emulate the sound chip
 * while it plays. So all that's done here, once, and what's left for it is to read and play:
 *
 *   images/<part>.sfc          as here
 *   data/cues/                 the cue files these were made with, which say what plays when
 *   audio/<part>.qoa           the recording from end to end, with its stretches' renders in place
 *   audio/<part>_loop<n>.qoa   once round each loop
 *   audio/<part>_sounds.bin    each sound the game makes itself
 *   audio/pack.txt             what's there, so that the 3DS can tell a copy that didn't finish
 *
 * Sound is at 32 kHz, which is all the broadcast had, as QOA: a fifth of the size, and little work
 * to play from any point. All of it is the player's own game and recordings: never to be shared. */
#include "export_3ds.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_parts.h"
#include "game_sounds.h"
#include "host_paths.h"

#define QOA_IMPLEMENTATION
#define QOA_NO_STDIO
#include "qoa.h"

enum {
    PACK_FORMAT = 1,
    RATE = GAME_SOUND_RATE,
    BLOCK = 4096,           /* samples read at a time */
    TAPS = 64,              /* to get from 48 kHz to RATE: 2 samples for each 3 */
    UP = 2, DOWN = 3,
    MOST_SOUND = RATE * 30, /* longer than any sound the game has */
    IMAGE_SIZE = 0x100000,
};

static char g_root[1024];  /* <dir>/3ds/PastVanishedSnow */
static FILE *g_list;

static void PathIn(char *path, size_t size, const char *leaf) { snprintf(path, size, "%s/%s", g_root, leaf); }

static bool MakeFolder(const char *path) {
    if (SDL_CreateDirectory(path))
        return true;
    fprintf(stderr, "[export] can't make %s: %s\n", path, SDL_GetError());
    return false;
}

/* Closes a file that's been written, and lists it. */
static bool Finish(FILE *f, const char *leaf, bool good) {
    long size = good ? ftell(f) : -1;
    good = good && size >= 0 && !ferror(f);
    good = fclose(f) == 0 && good;
    if (good)
        fprintf(g_list, "%s %ld\n", leaf, size);
    else
        fprintf(stderr, "[export] couldn't write %s: is the disk full?\n", leaf);
    return good;
}

static FILE *Create(const char *leaf) {
    char path[1200];
    PathIn(path, sizeof(path), leaf);
    FILE *f = fopen(path, "wb");
    if (!f)
        fprintf(stderr, "[export] can't write %s\n", path);
    return f;
}

static bool WriteWhole(const char *leaf, const void *bytes, size_t size) {
    FILE *f = Create(leaf);
    return f && Finish(f, leaf, fwrite(bytes, 1, size, f) == size);
}

/* ---- QOA, a piece at a time ------------------------------------------------------- */

typedef struct Writer {
    FILE *file;
    qoa_desc qoa;
    int16 waiting[QOA_FRAME_LEN * CHANNELS];
    unsigned count;
    long written;
    bool good;
} Writer;

static void StartQoa(qoa_desc *qoa, int channels) {
    static const int kFirst[QOA_LMS_LEN] = {0, 0, -(1 << 13), 1 << 14};  /* as qoa_encode has them */
    memset(qoa, 0, sizeof(*qoa));
    qoa->channels = (unsigned)channels;
    qoa->samplerate = RATE;
    for (int c = 0; c < channels; c++) {
        for (int i = 0; i < QOA_LMS_LEN; i++)
            qoa->lms[c].weights[i] = kFirst[i];
    }
}

static void Header(Writer *w) {
    unsigned char bytes[8];
    w->qoa.samples = (unsigned)w->written;
    qoa_encode_header(&w->qoa, bytes);
    w->good = fwrite(bytes, 1, sizeof(bytes), w->file) == sizeof(bytes) && w->good;
}

static void Flush(Writer *w) {
    unsigned char bytes[QOA_FRAME_SIZE(CHANNELS, QOA_SLICES_PER_FRAME)];
    if (!w->count)
        return;
    unsigned size = qoa_encode_frame(w->waiting, &w->qoa, w->count, bytes);
    w->good = fwrite(bytes, 1, size, w->file) == size && w->good;
    w->written += w->count;
    w->count = 0;
}

static void Write(Writer *w, const int16 *pcm, long samples) {
    while (samples > 0) {
        unsigned room = QOA_FRAME_LEN - w->count, take = samples < (long)room ? (unsigned)samples : room;
        memcpy(w->waiting + w->count * CHANNELS, pcm, take * CHANNELS * sizeof(int16));
        pcm += take * CHANNELS;
        samples -= take;
        w->count += take;
        if (w->count == QOA_FRAME_LEN)
            Flush(w);
    }
}

static bool OpenWriter(Writer *w, const char *leaf) {
    memset(w, 0, sizeof(*w));
    w->file = Create(leaf);
    w->good = true;
    StartQoa(&w->qoa, CHANNELS);
    if (w->file)
        Header(w);  /* again at the end, once the length is known */
    return w->file != NULL;
}

static bool CloseWriter(Writer *w, const char *leaf) {
    Flush(w);
    w->good = w->good && fseek(w->file, 0, SEEK_SET) == 0;
    if (w->good)
        Header(w);
    w->good = w->good && fseek(w->file, 0, SEEK_END) == 0;
    return Finish(w->file, leaf, w->good);
}

/* ---- to 32 kHz ---------------------------------------------------------------------- */

static int16 Clamp(double value) { return (int16)lrint(value > 32767 ? 32767 : value < -32768 ? -32768 : value); }

/* A low pass at 15.5 kHz for each of the two places a sample can fall between the input's. */
static const float *Kernel(int place) {
    static float kernel[UP][TAPS];
    if (kernel[0][TAPS / 2] == 0) {
        const double kPi = 3.14159265358979323846, cutoff = 15500.0 / (RATE * DOWN / UP);
        for (int p = 0; p < UP; p++) {
            double sum = 0;
            for (int i = 0; i < TAPS; i++) {
                double x = i - (TAPS / 2 - 1) - (double)p / UP, t = (x + TAPS / 2) / TAPS;
                double window = 0.42 - 0.5 * cos(2 * kPi * t) + 0.08 * cos(4 * kPi * t);
                double sinc = fabs(x) < 1e-9 ? 2 * cutoff : sin(2 * kPi * cutoff * x) / (kPi * x);
                kernel[p][i] = (float)(sinc * window);
                sum += kernel[p][i];
            }
            for (int i = 0; i < TAPS; i++)
                kernel[p][i] = (float)(kernel[p][i] / sum);
        }
    }
    return kernel[place];
}

/* Reads `count` samples from `at`, of a source at its own rate. Outside it there's silence, or for a
 * loop, the other end. */
typedef bool ReadSamples(void *source, long at, int16 *out, int count);

static bool Convert(Writer *w, ReadSamples *read, void *source, int rate, long out_samples) {
    static int16 in[(BLOCK * DOWN / UP + TAPS + 2) * CHANNELS], out[BLOCK * CHANNELS];
    if (rate != RATE && rate * UP != RATE * DOWN) {
        fprintf(stderr, "[export] a recording at %d Hz isn't one of the known ones\n", rate);
        return false;
    }
    for (long done = 0; done < out_samples;) {
        int count = out_samples - done < BLOCK ? (int)(out_samples - done) : BLOCK;
        if (rate == RATE) {
            if (!read(source, done, out, count))
                return false;
        } else {
            const long first = done * DOWN / UP - (TAPS / 2 - 1);
            const int need = (int)((done + count - 1) * DOWN / UP - done * DOWN / UP) + TAPS;
            if (!read(source, first, in, need))
                return false;
            for (int i = 0; i < count; i++) {
                const long at = (done + i) * DOWN;
                const float *kernel = Kernel((int)(at % UP));
                const int16 *from = in + (at / UP - done * DOWN / UP) * CHANNELS;
                double sum[CHANNELS] = {0};
                for (int t = 0; t < TAPS; t++) {
                    for (int c = 0; c < CHANNELS; c++)
                        sum[c] += from[t * CHANNELS + c] * kernel[t];
                }
                for (int c = 0; c < CHANNELS; c++)
                    out[i * CHANNELS + c] = Clamp(sum[c]);
            }
        }
        Write(w, out, count);
        done += count;
    }
    return true;
}

/* ---- a part's recording ----------------------------------------------------------- */

typedef struct Timeline {
    AudioPart *part;
    long at, end;         /* where the recording's reader is, or -1; the last sample there is */
} Timeline;

/* The recording where the cleaning left it alone, and its renders elsewhere: what AudioOnFrame
 * plays outside the loops. */
static bool ReadTimeline(void *source, long at, int16 *out, int count) {
    Timeline *t = (Timeline *)source;
    AudioPart *p = t->part;
    while (count > 0) {
        long most = count;
        if (at < 0 || at >= t->end) {
            most = at < 0 && -at < most ? -at : most;
            memset(out, 0, (size_t)(most * CHANNELS) * sizeof(int16));
        } else {
            const Filtered *here = NULL;
            most = t->end - at < most ? t->end - at : most;
            for (int i = 0; i < p->filtered_count && !here; i++) {
                Filtered *f = &p->filtered[i];
                if (at >= f->first + f->samples || SDL_GetAtomicInt(&f->ready) != FILTERED_RENDERED)
                    continue;
                if (at >= f->first)
                    here = f;
                long until = here ? f->first + f->samples : f->first;
                most = until - at < most ? until - at : most;
            }
            if (here) {
                if (!FilteredTake(p, here, at - here->first, out, (int)most))
                    return false;
                t->at = -1;
            } else {
                int16 *pcm;
                if (t->at != at)
                    RecordingSeek(p, p->recording.sample_rate, (double)at / p->recording.sample_rate);
                int got = RecordingTake(&pcm, most < READER_READY_SAMPLES ? (int)most : READER_READY_SAMPLES);
                if (!got) {  /* its end, a little before the file's length says */
                    t->end = at;
                    continue;
                }
                memcpy(out, pcm, (size_t)(got * CHANNELS) * sizeof(int16));
                most = got;
                t->at = at + got;
            }
        }
        at += most;
        out += most * CHANNELS;
        count -= (int)most;
    }
    return true;
}

typedef struct Round {
    const int16 *pcm;
    long samples;
} Round;

static bool ReadRound(void *source, long at, int16 *out, int count) {
    const Round *r = (const Round *)source;
    for (int i = 0; i < count; i++, at++) {
        long from = at % r->samples;
        from = from < 0 ? from + r->samples : from;
        memcpy(out + i * CHANNELS, r->pcm + from * CHANNELS, CHANNELS * sizeof(int16));
    }
    return true;
}

/* A loop nothing is rendered for: its takes, one after another, as the PC plays them. */
static int16 *LoopFromTakes(AudioPart *p, const Loop *loop, long samples) {
    const int rate = p->recording.sample_rate;
    int16 *pcm = (int16 *)calloc((size_t)samples * CHANNELS, sizeof(int16));
    for (int i = 0; pcm && i < loop->take_count; i++) {
        const Take *take = &loop->takes[i];
        long at = lround(take->phase * rate), end = i + 1 < loop->take_count ? lround((take->phase + take->length) * rate) : samples;
        const bool other = take->part >= 0 && PartLoad(take->part);
        const float gain[CHANNELS] = {take->part < 0 || other ? take->gain[0] : 1.0f, take->part < 0 || other ? take->gain[1] : 1.0f};
        RecordingSeek(other ? &g_parts[take->part] : p, rate, take->source + (double)at / rate);
        while (at < end && at < samples) {
            int16 *from;
            int got = RecordingTake(&from, end - at < READER_READY_SAMPLES ? (int)(end - at) : READER_READY_SAMPLES);
            if (!got)
                break;
            for (int n = 0; n < got * CHANNELS; n++)
                pcm[at * CHANNELS + n] = Clamp(from[n] * gain[n % CHANNELS]);
            at += got;
        }
    }
    return pcm;
}

static bool ExportLoop(int part, int index) {
    AudioPart *p = &g_parts[part];
    const Loop *loop = &p->loops[index];
    const int rate = p->recording.sample_rate;
    const long samples = lround(loop->period * rate);
    char leaf[64];
    if (!loop->take_count)
        return true;
    snprintf(leaf, sizeof(leaf), "audio/%s_loop%d.qoa", kPartKeys[part], index);
    int count = 1;
    int16 *made = LoopReady(loop) ? NULL : LoopFromTakes(p, loop, samples);
    Round round = {made ? made : LoopReady(loop) ? LoopTake(loop, 0, &count) : NULL, samples};
    Writer writer;
    bool good = round.pcm && OpenWriter(&writer, leaf);
    if (good) {
        writer.good = Convert(&writer, ReadRound, &round, rate, lround(loop->period * RATE));
        good = CloseWriter(&writer, leaf);
    }
    free(made);
    return good;
}

static bool ExportRecording(int part) {
    AudioPart *p = &g_parts[part];
    const int rate = p->recording.sample_rate;
    char leaf[64];
    snprintf(leaf, sizeof(leaf), "audio/%s.qoa", kPartKeys[part]);
    Timeline timeline = {p, -1, (long)p->recording.frame_count * READER_FRAME_SAMPLES};
    const double seconds = p->stop_at > 0 ? p->stop_at : (double)timeline.end / rate;
    Writer writer;
    if (!OpenWriter(&writer, leaf))
        return false;
    writer.good = Convert(&writer, ReadTimeline, &timeline, rate, lround(seconds * RATE));
    if (!CloseWriter(&writer, leaf))
        return false;
    for (int i = 0; i < p->loop_count; i++) {
        if (!ExportLoop(part, i))
            return false;
    }
    return true;
}

/* ---- the game's own sounds ---------------------------------------------------------- */

/* audio/<part>_sounds.bin: this, an entry for each sound, then the sounds. Little-endian. */
typedef struct SoundsHeader {
    char magic[4];  /* "PVSS" */
    uint32 format, count;
} SoundsHeader;

typedef struct SoundEntry {
    uint8 bank, music, number, channels;
    uint32 samples, at, size;  /* at: from the start of the file; a QOA file without its header */
} SoundEntry;

static int Channels(const int16 *pcm, long samples) {
    for (long i = 0; i < samples; i++) {
        if (pcm[i * 2] != pcm[i * 2 + 1])
            return 2;
    }
    return 1;
}

static bool ExportSounds(int part, const uint8 *image) {
    enum { MOST = GAME_SOUND_BANKS * (GAME_SOUND_EFFECTS + GAME_SOUND_MUSIC) };
    static SoundEntry entries[MOST];
    SoundsHeader header = {{'P', 'V', 'S', 'S'}, PACK_FORMAT, 0};
    char leaf[64];
    snprintf(leaf, sizeof(leaf), "audio/%s_sounds.bin", kPartKeys[part]);
    FILE *f = Create(leaf);
    if (!f)
        return false;
    uint32 at = sizeof(header) + sizeof(entries);
    bool good = fseek(f, (long)at, SEEK_SET) == 0;
    memset(entries, 0, sizeof(entries));
    /* Each part has the second bank in it, but only Chuuhen ever changes to it. */
    const int banks = part == PART_CHUUHEN ? GAME_SOUND_BANKS : 1;
    for (int bank = 0; bank < banks && good; bank++) {
        if (!GameSoundsStart(image, bank)) {
            fprintf(stderr, "[export] %s: no sounds in bank %d\n", kPartKeys[part], bank);
            good = false;
        }
        for (int i = 1; i < GAME_SOUND_EFFECTS + GAME_SOUND_MUSIC && good; i++) {
            const bool music = i >= GAME_SOUND_EFFECTS;
            long samples;
            bool ended;
            int16 *pcm = GameSoundRender(music, music ? i - GAME_SOUND_EFFECTS : i, MOST_SOUND, &samples, &ended);
            if (!pcm)
                continue;
            SoundEntry *entry = &entries[header.count++];
            *entry = (SoundEntry){(uint8)bank, music, (uint8)(music ? i - GAME_SOUND_EFFECTS : i),
                                  (uint8)Channels(pcm, samples), (uint32)samples, at, 0};
            if (entry->channels == 1) {
                for (long n = 0; n < samples; n++)
                    pcm[n] = pcm[n * 2];
            }
            qoa_desc qoa;
            StartQoa(&qoa, entry->channels);
            qoa.samples = (unsigned)samples;
            for (long n = 0; n < samples && good; n += QOA_FRAME_LEN) {
                unsigned char bytes[QOA_FRAME_SIZE(CHANNELS, QOA_SLICES_PER_FRAME)];
                unsigned count = samples - n < QOA_FRAME_LEN ? (unsigned)(samples - n) : QOA_FRAME_LEN;
                unsigned size = qoa_encode_frame(pcm + n * entry->channels, &qoa, count, bytes);
                good = fwrite(bytes, 1, size, f) == size;
                entry->size += size;
            }
            at += entry->size;
            free(pcm);
        }
    }
    GameSoundsStop();
    good = good && fseek(f, 0, SEEK_SET) == 0 && fwrite(&header, sizeof(header), 1, f) == 1 &&
           fwrite(entries, sizeof(entries), 1, f) == 1 && fseek(f, 0, SEEK_END) == 0;
    return Finish(f, leaf, good);
}

/* ---- all of it ------------------------------------------------------------------------ */

static bool CopyCues(const char *name) {
    char leaf[64], path[1200];
    snprintf(leaf, sizeof(leaf), "data/cues/%s.toml", name);
    if (!snesrecomp_exe_dir_path(leaf, path, sizeof(path)))
        snprintf(path, sizeof(path), "%s", leaf);
    size_t size = 0;
    void *bytes = SDL_LoadFile(path, &size);
    bool good = bytes && WriteWhole(leaf, bytes, size);
    if (!bytes)
        fprintf(stderr, "[export] can't read %s\n", path);
    SDL_free(bytes);
    return good;
}

bool Export3ds(const char *dir) {
    static const char *const kFolders[] = {"/3ds", "/3ds/PastVanishedSnow", "/3ds/PastVanishedSnow/images",
                                           "/3ds/PastVanishedSnow/audio", "/3ds/PastVanishedSnow/data",
                                           "/3ds/PastVanishedSnow/data/cues"};
    char path[1200];
    if (!MakeFolder(dir))
        return false;
    for (size_t i = 0; i < sizeof(kFolders) / sizeof(kFolders[0]); i++) {
        snprintf(path, sizeof(path), "%s%s", dir, kFolders[i]);
        if (!MakeFolder(path))
            return false;
    }
    snprintf(g_root, sizeof(g_root), "%s/3ds/PastVanishedSnow", dir);
    /* The list goes in last, under its own name: without it, an export that stopped is known for one. */
    char unfinished[1200], list[1200];
    PathIn(unfinished, sizeof(unfinished), "audio/pack.tmp");
    PathIn(list, sizeof(list), "audio/pack.txt");
    SDL_RemovePath(list);
    g_list = fopen(unfinished, "wb");
    if (!g_list) {
        fprintf(stderr, "[export] can't write to %s\n", g_root);
        return false;
    }
    fprintf(g_list, "format %d\n", PACK_FORMAT);

    bool good = CopyCues("sounds"), any = false;
    fprintf(stderr, "[export] getting the recordings ready: this takes a while the first time\n");
    PartsFinish();
    for (int part = 0; part < PART_COUNT && good; part++) {
        size_t size = 0;
        uint8 *image = SessionReadImage(part, &size);
        if (!image || size != IMAGE_SIZE) {
            fprintf(stderr, "[export] no image of %s: left out\n", SessionPartName(part));
            free(image);
            continue;
        }
        any = true;
        char leaf[64];
        snprintf(leaf, sizeof(leaf), "images/%s.sfc", kPartKeys[part]);
        fprintf(stderr, "[export] %s: the game's own sounds\n", SessionPartName(part));
        good = WriteWhole(leaf, image, size) && CopyCues(kPartKeys[part]) && ExportSounds(part, image);
        free(image);
        if (good && g_parts[part].loaded) {
            fprintf(stderr, "[export] %s: the recording\n", SessionPartName(part));
            good = ExportRecording(part);
        } else if (good) {
            fprintf(stderr, "[export] %s: no recording, so only the game's own sounds\n", SessionPartName(part));
        }
    }
    FilesClose();
    good = fclose(g_list) == 0 && good && any && SDL_RenamePath(unfinished, list);
    if (good)
        fprintf(stderr, "[export] done. Copy %s/3ds to the SD card. It's your own game: don't share it.\n", dir);
    return good;
}
