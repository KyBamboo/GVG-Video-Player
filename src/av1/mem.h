// SPDX-License-Identifier: BSD-2-Clause
// GVG Player: AV1 decoder, from dav1d 1.5.4 src/mem.h (BSD 2-Clause, notice below).
/*
 * Copyright © 2018, VideoLAN and dav1d authors
 * Copyright © 2018, Two Orioles, LLC
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice, this
 *    list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR
 * ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND
 * ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#ifndef AV1_SRC_MEM_H
#define AV1_SRC_MEM_H

#define TRACK_HEAP_ALLOCATIONS 0



#include "api.h"

#include "attributes.h"

#include "thread.h"

enum AllocationType {
    ALLOC_BLOCK,
    ALLOC_CDEF,
    ALLOC_CDF,
    ALLOC_COEF,
    ALLOC_COMMON_CTX,
    ALLOC_DAV1DDATA,
    ALLOC_IPRED,
    ALLOC_LF,
    ALLOC_LR,
    ALLOC_OBU_HDR,
    ALLOC_OBU_META,
    ALLOC_PAL,
    ALLOC_PIC,
    ALLOC_PIC_CTX,
    ALLOC_REFMVS,
    ALLOC_SEGMAP,
    ALLOC_THREAD_CTX,
    ALLOC_TILE,
    N_ALLOC_TYPES,
};

typedef struct Av1MemPoolBuffer {
    struct Av1MemPoolBuffer *next;
    size_t size;
} Av1MemPoolBuffer;

typedef struct Av1MemPool {
    pthread_mutex_t lock;
    Av1MemPoolBuffer *buf;
    int ref_cnt;
    int end;
#if TRACK_HEAP_ALLOCATIONS
    enum AllocationType type;
#endif
} Av1MemPool;

// TODO: Move this to a common location?
#define ROUND_UP(x,a) (((x)+((a)-1)) & ~((a)-1))

/*
 * Allocate align-byte aligned memory. The return value can be released
 * by calling the av1_free_aligned() function.
 * GVG Player: from rt.c's heap (zeroed), aligned by hand.
 */
static inline void *av1_alloc_aligned_internal(const size_t sz, const size_t align) {
    assert(!(align & (align - 1)));
    void *const buf = rt_alloc(sz + align + sizeof(void *));
    if (!buf) return NULL;

    void *const ptr = (void *)(((uintptr_t)buf + sizeof(void *) + align - 1) & ~(align - 1));
    ((void **)ptr)[-1] = buf;
    return ptr;
}

static inline void av1_free_aligned_internal(void *ptr) {
    if (ptr) rt_free(((void **)ptr)[-1]);
}

#if TRACK_HEAP_ALLOCATIONS
void *av1_malloc(enum AllocationType type, size_t sz);
void *av1_realloc(enum AllocationType type, void *ptr, size_t sz);
void *av1_alloc_aligned(enum AllocationType type, size_t sz, size_t align);
void av1_free(void *ptr);
void av1_free_aligned(void *ptr);
void av1_log_alloc_stats(Av1Context *c);
#else
#define av1_mem_pool_init(type, pool) av1_mem_pool_init(pool)
#define av1_malloc(type, sz) rt_alloc(sz)
#define av1_realloc(type, ptr, sz) rt_realloc(ptr, sz)
#define av1_alloc_aligned(type, sz, align) av1_alloc_aligned_internal(sz, align)
#define av1_free(ptr) rt_free(ptr)
#define av1_free_aligned(ptr) av1_free_aligned_internal(ptr)
#endif /* TRACK_HEAP_ALLOCATIONS */

void av1_mem_pool_push(Av1MemPool *pool, void *ptr);
void *av1_mem_pool_pop(Av1MemPool *pool, size_t size);
int av1_mem_pool_init(enum AllocationType type, Av1MemPool **pool);
void av1_mem_pool_end(Av1MemPool *pool);

static inline void av1_freep_aligned(void *ptr) {
    void **mem = (void **) ptr;
    if (*mem) {
        av1_free_aligned(*mem);
        *mem = NULL;
    }
}

#endif /* AV1_SRC_MEM_H */
