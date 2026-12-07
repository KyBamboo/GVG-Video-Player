// SPDX-License-Identifier: BSD-2-Clause
// GVG Player: AV1 decoder, from dav1d 1.5.4 src/picture.h (BSD 2-Clause, notice below).
/*
 * Copyright © 2018-2021, VideoLAN and dav1d authors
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

#ifndef AV1_SRC_PICTURE_H
#define AV1_SRC_PICTURE_H

#include <stdatomic.h>

#include "thread.h"
#include "picture_pub.h"

#include "thread_data.h"
#include "ref.h"

enum PlaneType {
    PLANE_TYPE_Y,
    PLANE_TYPE_UV,
    PLANE_TYPE_BLOCK,
    PLANE_TYPE_ALL,
};

enum PictureFlags {
    PICTURE_FLAG_NEW_SEQUENCE =       1 << 0,
    PICTURE_FLAG_NEW_OP_PARAMS_INFO = 1 << 1,
    PICTURE_FLAG_NEW_TEMPORAL_UNIT  = 1 << 2,
};

typedef struct Av1ThreadPicture {
    Av1Picture p;
    int visible;
    // This can be set for inter frames, non-key intra frames, or for invisible
    // keyframes that have not yet been made visible using the show-existing-frame
    // mechanism.
    int showable;
    enum PictureFlags flags;
    // [0] block data (including segmentation map and motion vectors)
    // [1] pixel data
    atomic_uint *progress;
} Av1ThreadPicture;

typedef struct Av1PictureBuffer {
    void *data;
    struct Av1PictureBuffer *next;
} Av1PictureBuffer;

/*
 * Allocate a picture with custom border size.
 */
int av1_thread_picture_alloc(Av1Context *c, Av1FrameContext *f, const int bpc);

/**
 * Allocate a picture with identical metadata to an existing picture.
 * The width is a separate argument so this function can be used for
 * super-res, where the width changes, but everything else is the same.
 * For the more typical use case of allocating a new image of the same
 * dimensions, use src->p.w as width.
 */
int av1_picture_alloc_copy(Av1Context *c, Av1Picture *dst, const int w,
                             const Av1Picture *src);

/**
 * Create a copy of a picture.
 */
void av1_picture_ref(Av1Picture *dst, const Av1Picture *src);
void av1_thread_picture_ref(Av1ThreadPicture *dst,
                              const Av1ThreadPicture *src);
void av1_thread_picture_move_ref(Av1ThreadPicture *dst,
                                   Av1ThreadPicture *src);
void av1_thread_picture_unref(Av1ThreadPicture *p);

/**
 * Move a picture reference.
 */
void av1_picture_move_ref(Av1Picture *dst, Av1Picture *src);

int av1_default_picture_alloc(Av1Picture *p, void *cookie);
void av1_default_picture_release(Av1Picture *p, void *cookie);
void av1_picture_unref_internal(Av1Picture *p);

struct itut_t35_ctx_context {
    Av1ITUTT35 *itut_t35;
    size_t n_itut_t35;
    Av1Ref ref;
};

void av1_picture_free_itut_t35(const uint8_t *data, void *user_data);
void av1_picture_copy_props(Av1Picture *p,
                              Av1ContentLightLevel *content_light, Av1Ref *content_light_ref,
                              Av1MasteringDisplay *mastering_display, Av1Ref *mastering_display_ref,
                              Av1ITUTT35 *itut_t35, Av1Ref *itut_t35_ref, size_t n_itut_t35,
                              const Av1DataProps *props);

/**
 * Get event flags from picture flags.
 */
enum Av1EventFlags av1_picture_get_event_flags(const Av1ThreadPicture *p);

#endif /* AV1_SRC_PICTURE_H */
