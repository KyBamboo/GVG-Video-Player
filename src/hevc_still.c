// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// hevc_still.c - HEVC pictures on their own. See hevc_still.h.
//
// An hvcC (ISO/IEC 14496-15 8.3.3.1): 22 bytes of profile, level and format, lengthSizeMinusOne in the low bits of
// byte 21, then arrays of NAL units (VPS, SPS, PPS, SEI), each a type byte, a count and that many units with 16-bit
// lengths. The picture itself is NAL units with lengths of that size before them; any parameter sets among them
// count too. An IRAP picture needs no reference: it is decoded with an empty reference picture set, its POC its
// slice header's.
#include "hevc_still.h"
#include "bits.h"

typedef struct Job {
    HevcParams *ps;
    HevcSwNal *nals;
    int nal_count;
    int pps_id;
    int32_t poc;
} Job;

static void done(void *user, int tag)
{
    (void)user;
    (void)tag;
}

static bool parse_ps(HevcParams *ps, const uint8_t *nal, size_t len, uint8_t *rbsp)
{
    int type = nal[0] >> 1 & 0x3f;
    if (type != HEVC_NAL_SPS && type != HEVC_NAL_PPS)
        return true;
    size_t n = bits_unescape(nal, len, rbsp);
    return type == HEVC_NAL_SPS ? hevc_parse_sps(ps, rbsp, n) : hevc_parse_pps(ps, rbsp, n);
}

// The parameter sets of an hvcC into ps; its NAL length size, 0 if it's broken
static int read_hvcc(HevcParams *ps, const uint8_t *c, size_t n, uint8_t *rbsp)
{
    if (n < 23)
        return 0;
    int nls = (c[21] & 3) + 1;
    size_t p = 23;
    for (int a = 0, arrays = c[22]; a < arrays && p + 3 <= n; a++) {
        uint32_t count = (uint32_t)c[p + 1] << 8 | c[p + 2];
        p += 3;
        for (uint32_t i = 0; i < count && p + 2 <= n; i++) {
            size_t len = (size_t)c[p] << 8 | c[p + 1];
            if (p + 2 + len > n)
                return 0;
            if (len >= 2)
                parse_ps(ps, c + p + 2, len, rbsp);
            p += 2 + len;
        }
    }
    return nls;
}

// The picture's slices, its parameter sets parsed; false if it isn't a picture we can decode on its own
static bool prepare(Job *j, const uint8_t *hvcc, size_t hvcc_size, const uint8_t *data, size_t size, uint8_t *rbsp,
                    char *err, size_t errcap)
{
    int nls = read_hvcc(j->ps, hvcc, hvcc_size, rbsp);
    if (!nls) {
        rt_strcpy(err, errcap, "a broken hvcC");
        return false;
    }
    int cap = 16;
    j->nals = rt_alloc((size_t)cap * sizeof(HevcSwNal));
    bool have_header = false;
    for (size_t p = 0; j->nals && p + (size_t)nls <= size;) {
        size_t len = 0;
        for (int i = 0; i < nls; i++)
            len = len << 8 | data[p + (size_t)i];
        p += (size_t)nls;
        if (len < 2 || len > size - p)
            break;
        const uint8_t *nal = data + p;
        p += len;
        int type = nal[0] >> 1 & 0x3f, layer = (nal[0] & 1) << 5 | nal[1] >> 3;
        if (layer)
            continue;
        if (type == HEVC_NAL_SPS || type == HEVC_NAL_PPS) {
            parse_ps(j->ps, nal, len, rbsp);
            continue;
        }
        if (!hevc_is_slice(type))
            continue;
        if (!have_header) {
            HevcSliceHeader sh;
            size_t n = bits_unescape(nal, RT_MIN(len, (size_t)4096), rbsp);
            if (!hevc_parse_slice_header(j->ps, rbsp, n, NULL, &sh) || !sh.first_slice_in_pic) {
                rt_strcpy(err, errcap, "a slice header we can't read");
                return false;
            }
            if (!hevc_is_irap(type)) {
                rt_strcpy(err, errcap, "not an IRAP picture");
                return false;
            }
            j->pps_id = (int)sh.pps_id;
            j->poc = hevc_is_idr(type) ? 0 : (int32_t)sh.poc_lsb;
            have_header = true;
        }
        if (j->nal_count == cap) {
            cap *= 2;
            HevcSwNal *more = rt_realloc(j->nals, (size_t)cap * sizeof(HevcSwNal));
            if (!more)
                return false;
            j->nals = more;
        }
        j->nals[j->nal_count].data = nal;
        j->nals[j->nal_count++].size = len;
    }
    if (!have_header) {
        rt_strcpy(err, errcap, "no slices");
        return false;
    }
    return true;
}

bool hevc_still_decode(int count, const uint8_t *const *hvcc, const size_t *hvcc_size, const uint8_t *const *data,
                       const size_t *size, HevcStill *out, char *err, size_t errcap)
{
    memset(out, 0, (size_t)count * sizeof(*out));
    Job *jobs = rt_alloc((size_t)count * sizeof(Job));
    uint8_t *rbsp = rt_alloc(65536 + 4096);
    if (!jobs || !rbsp) {
        rt_free(jobs);
        rt_free(rbsp);
        rt_strcpy(err, errcap, "out of memory");
        return false;
    }
    HevcSwDecoder *dec = hevc_sw_create(count > 1 ? 0 : 1);
    int decoded = 0;
    for (int i = 0; i < count && dec; i++) {
        Job *j = &jobs[i];
        j->ps = rt_alloc(sizeof(HevcParams));
        if (!j->ps || !prepare(j, hvcc[i], hvcc_size[i], data[i], size[i], rbsp, err, errcap))
            continue;
        const HevcPps *pps = &j->ps->pps[j->pps_id];
        const HevcSps *sps = &j->ps->sps[pps->sps_id];
        out[i].frame = hevc_sw_frame_alloc(sps);
        if (!out[i].frame)
            continue;
        out[i].colour_primaries = sps->colour_primaries;
        out[i].transfer = sps->transfer;
        out[i].matrix_coeffs = sps->matrix_coeffs;
        out[i].full_range = sps->full_range;
        out[i].crop_left = sps->crop_left, out[i].crop_right = sps->crop_right;
        out[i].crop_top = sps->crop_top, out[i].crop_bottom = sps->crop_bottom;
        HevcSwRps rps;
        memset(&rps, 0, sizeof(rps));
        HevcSwPicture pic = { .ps = j->ps, .pps_id = j->pps_id, .poc = j->poc, .out = out[i].frame, .rps = &rps,
                              .nals = j->nals, .nal_count = j->nal_count, .display = false, .done = done,
                              .user = NULL, .tag = i };
        hevc_sw_submit(dec, &pic); // (the decoder copies what it keeps: the next picture may go to another thread)
        out[i].ok = true;
    }
    for (int i = 0; i < count; i++)
        if (out[i].ok) {
            hevc_sw_wait(out[i].frame);
            decoded++;
        }
    hevc_sw_destroy(dec);
    for (int i = 0; i < count; i++) {
        rt_free(jobs[i].ps);
        rt_free(jobs[i].nals);
    }
    rt_free(jobs);
    rt_free(rbsp);
    if (!decoded && !err[0])
        rt_strcpy(err, errcap, "no picture decoded");
    return decoded > 0;
}

bool hevc_config_colour(const uint8_t *hvcc, size_t n, int *matrix, bool *full_range, int *primaries, int *transfer)
{
    HevcParams *ps = rt_alloc(sizeof(HevcParams));
    uint8_t *rbsp = rt_alloc(65536 + 4096);
    bool ok = ps && rbsp && read_hvcc(ps, hvcc, n, rbsp);
    int i = 0;
    while (ok && i < HEVC_MAX_SPS && !ps->sps[i].valid)
        i++;
    ok = ok && i < HEVC_MAX_SPS;
    if (ok) {
        *matrix = ps->sps[i].matrix_coeffs;
        *full_range = ps->sps[i].full_range;
        *primaries = ps->sps[i].colour_primaries;
        *transfer = ps->sps[i].transfer;
    }
    rt_free(ps);
    rt_free(rbsp);
    return ok;
}

void hevc_still_free(HevcStill *s)
{
    hevc_sw_frame_free(s->frame);
    memset(s, 0, sizeof(*s));
}
