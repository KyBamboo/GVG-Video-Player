// SPDX-License-Identifier: BSD-2-Clause
// GVG Player: AV1 decoder, from dav1d 1.5.4 src/data.c (BSD 2-Clause, notice below).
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

#include "config.h"


#include <stdint.h>

#include <string.h>

#include "data_pub.h"

#include "attributes.h"
#include "validate.h"

#include "data.h"
#include "ref.h"

uint8_t *av1_data_create_internal(Av1Data *const buf, const size_t sz) {
    validate_input_or_ret(buf != NULL, NULL);

    if (sz > SIZE_MAX / 2) return NULL;
    buf->ref = av1_ref_create(ALLOC_DAV1DDATA, sz);
    if (!buf->ref) return NULL;
    buf->data = buf->ref->const_data;
    buf->sz = sz;
    av1_data_props_set_defaults(&buf->m);
    buf->m.size = sz;

    return buf->ref->data;
}

int av1_data_wrap_internal(Av1Data *const buf, const uint8_t *const ptr,
                             const size_t sz,
                             void (*const free_callback)(const uint8_t *data,
                                                         void *cookie),
                             void *const cookie)
{
    validate_input_or_ret(buf != NULL, AV1_ERR(EINVAL));
    validate_input_or_ret(ptr != NULL, AV1_ERR(EINVAL));
    validate_input_or_ret(free_callback != NULL, AV1_ERR(EINVAL));

    if (sz > SIZE_MAX / 2) return AV1_ERR(EINVAL);
    Av1Ref *const ref = av1_malloc(ALLOC_DAV1DDATA, sizeof(Av1Ref));
    if (!ref) return AV1_ERR(ENOMEM);

    buf->ref = av1_ref_init(ref, ptr, free_callback, cookie, 1);
    buf->data = ptr;
    buf->sz = sz;
    av1_data_props_set_defaults(&buf->m);
    buf->m.size = sz;

    return 0;
}

int av1_data_wrap_user_data_internal(Av1Data *const buf,
                                       const uint8_t *const user_data,
                                       void (*const free_callback)(const uint8_t *user_data,
                                                                   void *cookie),
                                       void *const cookie)
{
    validate_input_or_ret(buf != NULL, AV1_ERR(EINVAL));
    validate_input_or_ret(free_callback != NULL, AV1_ERR(EINVAL));

    Av1Ref *const ref = av1_malloc(ALLOC_DAV1DDATA, sizeof(Av1Ref));
    if (!ref) return AV1_ERR(ENOMEM);

    buf->m.user_data.ref = av1_ref_init(ref, user_data, free_callback, cookie, 1);
    buf->m.user_data.data = user_data;

    return 0;
}

void av1_data_ref(Av1Data *const dst, const Av1Data *const src) {
    assert(dst != NULL);
    assert(dst->data == NULL);
    assert(src != NULL);

    if (src->ref) {
        assert(src->data != NULL);
        av1_ref_inc(src->ref);
    }
    if (src->m.user_data.ref) av1_ref_inc(src->m.user_data.ref);
    *dst = *src;
}

void av1_data_props_copy(Av1DataProps *const dst,
                           const Av1DataProps *const src)
{
    assert(dst != NULL);
    assert(src != NULL);

    av1_ref_dec(&dst->user_data.ref);
    *dst = *src;
    if (dst->user_data.ref) av1_ref_inc(dst->user_data.ref);
}

void av1_data_props_set_defaults(Av1DataProps *const props) {
    assert(props != NULL);

    memset(props, 0, sizeof(*props));
    props->timestamp = INT64_MIN;
    props->offset = -1;
}

void av1_data_props_unref_internal(Av1DataProps *const props) {
    validate_input(props != NULL);

    struct Av1Ref *user_data_ref = props->user_data.ref;
    av1_data_props_set_defaults(props);
    av1_ref_dec(&user_data_ref);
}

void av1_data_unref_internal(Av1Data *const buf) {
    validate_input(buf != NULL);

    struct Av1Ref *user_data_ref = buf->m.user_data.ref;
    if (buf->ref) {
        validate_input(buf->data != NULL);
        av1_ref_dec(&buf->ref);
    }
    memset(buf, 0, sizeof(*buf));
    av1_data_props_set_defaults(&buf->m);
    av1_ref_dec(&user_data_ref);
}
