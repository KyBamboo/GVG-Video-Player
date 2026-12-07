// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// swpool.c - worker threads and frame progress for the software decoders.
#include "swpool.h"

#define MAX_THREADS 16

// One lock and condition variable for the progress of all frames: rows
// complete a few thousand times a second, so contention is negligible.
static SRWLOCK progress_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE progress_cv = CONDITION_VARIABLE_INIT;

void swpool_set_progress(int32_t *progress, int32_t rows)
{
    AcquireSRWLockExclusive(&progress_lock);
    __atomic_store_n(progress, rows, __ATOMIC_RELEASE);
    ReleaseSRWLockExclusive(&progress_lock);
    WakeAllConditionVariable(&progress_cv);
}

void swpool_wait_progress(const int32_t *progress, int32_t row)
{
    AcquireSRWLockExclusive(&progress_lock);
    while (__atomic_load_n(progress, __ATOMIC_ACQUIRE) <= row)
        SleepConditionVariableSRW(&progress_cv, &progress_lock, INFINITE, 0);
    ReleaseSRWLockExclusive(&progress_lock);
}

typedef struct Worker {
    SwPool *pool;
    HANDLE thread;
    void *state;
    bool busy; // has a picture; guarded by pool->lock
} Worker;

struct SwPool {
    SRWLOCK lock;
    CONDITION_VARIABLE changed; // a worker got a picture or finished one, or quit
    bool quit;
    int count;
    void (*free_state)(void *);
    void (*run)(void *);
    Worker workers[MAX_THREADS];
};

static DWORD WINAPI worker_main(void *arg)
{
    Worker *w = arg;
    SwPool *p = w->pool;
    for (;;) {
        AcquireSRWLockExclusive(&p->lock);
        while (!w->busy && !p->quit)
            SleepConditionVariableSRW(&p->changed, &p->lock, INFINITE, 0);
        bool quit = !w->busy;
        ReleaseSRWLockExclusive(&p->lock);
        if (quit)
            return 0;
        p->run(w->state);
        AcquireSRWLockExclusive(&p->lock);
        w->busy = false;
        ReleaseSRWLockExclusive(&p->lock);
        WakeAllConditionVariable(&p->changed);
    }
}

SwPool *swpool_create(int threads, void *(*make_state)(void), void (*free_state)(void *), void (*run)(void *))
{
    if (threads <= 0) {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        threads = (int)si.dwNumberOfProcessors;
    }
    threads = RT_CLAMP(threads, 1, MAX_THREADS);
    SwPool *p = rt_alloc(sizeof(*p));
    if (!p)
        return NULL;
    InitializeSRWLock(&p->lock);
    InitializeConditionVariable(&p->changed);
    p->free_state = free_state;
    p->run = run;
    for (int i = 0; i < threads; i++) {
        Worker *w = &p->workers[i];
        w->pool = p;
        w->state = make_state();
        if (!w->state)
            break;
        // With one thread the caller decodes; otherwise every worker has a thread.
        if (threads > 1 && !(w->thread = CreateThread(NULL, 0, worker_main, w, 0, NULL))) {
            free_state(w->state);
            break;
        }
        p->count++;
    }
    if (!p->count) {
        rt_free(p);
        return NULL;
    }
    return p;
}

void swpool_destroy(SwPool *p)
{
    if (!p)
        return;
    AcquireSRWLockExclusive(&p->lock);
    p->quit = true;
    ReleaseSRWLockExclusive(&p->lock);
    WakeAllConditionVariable(&p->changed);
    for (int i = 0; i < p->count; i++) {
        Worker *w = &p->workers[i];
        if (w->thread) { // finishes its picture first
            WaitForSingleObject(w->thread, INFINITE);
            CloseHandle(w->thread);
        }
        p->free_state(w->state);
    }
    rt_free(p);
}

int swpool_threads(const SwPool *p)
{
    return p->count;
}

bool swpool_worker_idle(SwPool *p)
{
    bool idle = false;
    AcquireSRWLockShared(&p->lock);
    for (int i = 0; i < p->count && !idle; i++)
        idle = !p->workers[i].busy;
    ReleaseSRWLockShared(&p->lock);
    return idle;
}

void *swpool_begin(SwPool *p)
{
    Worker *w = NULL;
    AcquireSRWLockExclusive(&p->lock);
    for (;;) {
        for (int i = 0; i < p->count && !w; i++)
            if (!p->workers[i].busy)
                w = &p->workers[i];
        if (w)
            break;
        SleepConditionVariableSRW(&p->changed, &p->lock, INFINITE, 0);
    }
    ReleaseSRWLockExclusive(&p->lock);
    return w->state; // only the submitting thread makes workers busy, so it stays idle
}

void swpool_commit(SwPool *p, void *state)
{
    Worker *w = NULL;
    for (int i = 0; i < p->count && !w; i++)
        if (p->workers[i].state == state)
            w = &p->workers[i];
    if (!w->thread) {
        p->run(state);
        return;
    }
    AcquireSRWLockExclusive(&p->lock);
    w->busy = true;
    ReleaseSRWLockExclusive(&p->lock);
    WakeAllConditionVariable(&p->changed);
}
