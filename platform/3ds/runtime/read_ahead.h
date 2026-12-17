#pragma once
#include <stdio.h>

#include "types.h"

/* Reads from the SD card without keeping the game waiting: a request can take 10 ms or more on an
 * Old 3DS, of the 16 there are. The platform does the reading: on the 3DS a thread of its own, and
 * on a PC, where these run for checking, at once. */
typedef struct ReadJob {
    FILE *file;
    long at;
    int size;     /* in: how much to read */
    void *to;
    int got;      /* out: how much there was */
    int done;     /* set last, atomically */
} ReadJob;

/* From the platform. The job and its buffer are its own until it's done. */
void ReadJobStart(ReadJob *job);

static inline bool ReadJobDone(ReadJob *job) { return __atomic_load_n(&job->done, __ATOMIC_ACQUIRE) != 0; }
static inline void ReadJobFinish(ReadJob *job, int got) {
    job->got = got;
    __atomic_store_n(&job->done, 1, __ATOMIC_RELEASE);
}
