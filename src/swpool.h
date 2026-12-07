// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// swpool.h - frame threading for the software decoders.
//
// Each worker thread owns some per-thread state (a decoding context and a
// copy of the picture to decode) and decodes one whole picture at a time,
// so consecutive pictures are decoded in parallel. A picture depends only
// on rows of its reference pictures: every frame carries a progress count
// (rows that are final, loop filters included), and a decoder waits for the
// rows its motion vectors point into. Every dependency points to an earlier
// picture and each submitted picture has a running worker, so waits end.
#pragma once
#include "rt.h"

#define SWPOOL_DONE 0x7fffffff // progress of a finished picture

typedef struct SwPool SwPool;

// make_state/free_state create and destroy one worker's state; run decodes
// the picture that was put into it. threads <= 0 means one per processor;
// with 1 thread, pictures are decoded on the submitting thread.
SwPool *swpool_create(int threads, void *(*make_state)(void), void (*free_state)(void *), void (*run)(void *));
void swpool_destroy(SwPool *p); // finishes pictures in flight first
int swpool_threads(const SwPool *p);

// Submitting takes an idle worker's state (waiting while all are busy), fills
// it in, then commits it. Only one thread may submit.
void *swpool_begin(SwPool *p);
void swpool_commit(SwPool *p, void *state);
bool swpool_worker_idle(SwPool *p);

// Frame progress. Readers wait until *progress > row.
void swpool_set_progress(int32_t *progress, int32_t rows);
void swpool_wait_progress(const int32_t *progress, int32_t row);

static inline void swpool_wait_row(const int32_t *progress, int32_t row)
{
    if (__atomic_load_n(progress, __ATOMIC_ACQUIRE) <= row)
        swpool_wait_progress(progress, row);
}

static inline bool swpool_finished(const int32_t *progress)
{
    return __atomic_load_n(progress, __ATOMIC_ACQUIRE) == SWPOOL_DONE;
}
