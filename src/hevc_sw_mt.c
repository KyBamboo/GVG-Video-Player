// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// hevc_sw_mt.c - frame threading for the software HEVC decoder (swpool.c):
// each worker owns a decoding context and a private copy of its picture.
#include "hevc_sw_int.h"
#include "swpool.h"

bool hevc_sw_finished(const HevcSwFrame *f)
{
    return swpool_finished(&f->progress);
}

void hevc_sw_wait(const HevcSwFrame *f)
{
    swpool_wait_row(&f->progress, HEVC_SW_DONE - 1);
}

// One worker's state: a decoding context and the picture it decodes, with
// private copies of everything the caller may reuse.
typedef struct Job {
    HevcSw *ctx;
    HevcParams *ps;
    int32_t poc;
    HevcSwFrame *out;
    HevcSwRps rps;
    HevcSwNal *nals;
    int nal_count, nal_cap;
    uint8_t *data;
    size_t data_cap;
    bool display;
    void (*done)(void *user, int tag);
    void *user;
    int tag;
} Job;

static void *make_job(void)
{
    Job *j = rt_alloc(sizeof(*j));
    if (!j)
        return NULL;
    j->ctx = sw_context_create();
    j->ps = rt_alloc(sizeof(HevcParams));
    if (!j->ctx || !j->ps) {
        sw_context_destroy(j->ctx);
        rt_free(j->ps);
        rt_free(j);
        return NULL;
    }
    return j;
}

static void free_job(void *state)
{
    Job *j = state;
    sw_context_destroy(j->ctx);
    rt_free(j->ps);
    rt_free(j->nals);
    rt_free(j->data);
    rt_free(j);
}

static volatile LONG errors_logged;

static void run_job(void *state)
{
    Job *j = state;
    if (!sw_decode_picture(j->ctx, j->ps, j->poc, j->out, &j->rps, j->nals, j->nal_count)
        && InterlockedIncrement(&errors_logged) <= 5)
        rt_log("hevc: software decode of POC %d had errors", j->poc);
    if (j->display)
        sw_make_display(j->out);
    sw_set_progress(j->out, HEVC_SW_DONE);
    if (j->done)
        j->done(j->user, j->tag);
}

HevcSwDecoder *hevc_sw_create(int threads)
{
    return (HevcSwDecoder *)swpool_create(threads, make_job, free_job, run_job);
}

void hevc_sw_destroy(HevcSwDecoder *dec)
{
    swpool_destroy((SwPool *)dec);
}

int hevc_sw_threads(const HevcSwDecoder *dec)
{
    return swpool_threads((const SwPool *)dec);
}

bool hevc_sw_worker_idle(HevcSwDecoder *dec)
{
    return swpool_worker_idle((SwPool *)dec);
}

// Copy the picture into an idle worker's job; false if out of memory.
static bool take_picture(Job *j, const HevcSwPicture *pic)
{
    j->rps = *pic->rps;
    j->poc = pic->poc;
    j->out = pic->out;
    j->display = pic->display;
    j->done = pic->done;
    j->user = pic->user;
    j->tag = pic->tag;
    j->nal_count = 0;
    const HevcPps *pps = &pic->ps->pps[pic->pps_id];
    j->ps->pps[pic->pps_id] = *pps;
    j->ps->sps[pps->sps_id] = pic->ps->sps[pps->sps_id];

    size_t total = 0;
    for (int i = 0; i < pic->nal_count; i++)
        total += pic->nals[i].size;
    if (total > j->data_cap) {
        rt_free(j->data);
        j->data_cap = total + total / 2;
        j->data = rt_alloc(j->data_cap);
        if (!j->data) {
            j->data_cap = 0;
            return false;
        }
    }
    if (pic->nal_count > j->nal_cap) {
        rt_free(j->nals);
        j->nal_cap = pic->nal_count + 16;
        j->nals = rt_alloc((size_t)j->nal_cap * sizeof(HevcSwNal));
        if (!j->nals) {
            j->nal_cap = 0;
            return false;
        }
    }
    uint8_t *p = j->data;
    for (int i = 0; i < pic->nal_count; i++) {
        memcpy(p, pic->nals[i].data, pic->nals[i].size);
        j->nals[i].data = p;
        j->nals[i].size = pic->nals[i].size;
        p += pic->nals[i].size;
    }
    j->nal_count = pic->nal_count;
    return true;
}

void hevc_sw_submit(HevcSwDecoder *dec, const HevcSwPicture *pic)
{
    Job *j = swpool_begin((SwPool *)dec);
    // The frame reads as unfinished from here on: later pictures that
    // reference it are submitted after this returns.
    __atomic_store_n(&pic->out->progress, 0, __ATOMIC_RELEASE);
    if (!take_picture(j, pic)) // decodes nothing, but still finishes the frame
        rt_log("hevc: out of memory for a picture");
    swpool_commit((SwPool *)dec, j);
}
