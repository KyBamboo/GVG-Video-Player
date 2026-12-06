// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// mpeg2.c - MPEG-1 and MPEG-2 video decoding. Clause numbers refer to ITU-T
// H.262 | ISO/IEC 13818-2 (Main and 4:2:2 profiles); MPEG-1 (ISO/IEC 11172-2) differs in the picture
// header's vectors, the slice and block syntax and the quantisation.
//
// Pictures come in whole: their slices are decoded as the start codes come,
// macroblock by macroblock straight into the frame, the prediction first
// and the residual added on top. Intra blocks are reconstructed as the MPEG
// reference decoder does it (the DC prediction starts at 0 and 128 is added
// back after the IDCT), which with the standard's double-precision IDCT
// makes our pictures identical to its output.
#include "mpeg2.h"
#include "mpeg2_tables.h"
#include <emmintrin.h> // SSE2 intrinsics (no library)

#define MAX_FRAMES 6
#ifdef MPEG2_TEST
int mpeg2_test_pic = -1, mpeg2_test_mb = -1, mpeg2_test_cur_pic = -1, mpeg2_test_cur_mb = -1;
#define TRACING (mpeg2_test_cur_pic == mpeg2_test_pic && mpeg2_test_cur_mb == mpeg2_test_mb)
#endif
#define PADDING 64 // zero bytes after the data, so the bit reader can look ahead

enum { PIC_I = 1, PIC_P = 2, PIC_B = 3, PIC_D = 4 };
enum { TOP_FIELD = 1, BOTTOM_FIELD = 2, FRAME_PICTURE = 3 };
enum { MC_FRAME, MC_FIELD, MC_16X8, MC_DUAL };

// ---------------------------------------------------------------------------
// Bits: an absolute bit position in a buffer followed by PADDING zero bytes

typedef struct Br {
    const uint8_t *buf;
    size_t pos, end; // bit positions; reading stops making sense past end
} Br;

static inline uint32_t br_peek(const Br *b, int n) // n <= 32
{
    uint64_t v;
    memcpy(&v, b->buf + (b->pos >> 3), 8);
    v = __builtin_bswap64(v) << (b->pos & 7);
    return (uint32_t)(v >> (64 - n));
}

static inline void br_skip(Br *b, int n)
{
    b->pos += (size_t)n;
}

static inline uint32_t br_get(Br *b, int n)
{
    if (!n)
        return 0;
    uint32_t v = br_peek(b, n);
    b->pos += (size_t)n;
    return v;
}

static inline bool br_over(const Br *b)
{
    return b->pos > b->end;
}

// ---------------------------------------------------------------------------
// Variable-length codes: a table indexed by the first `bits` bits whose
// entries are either a symbol (value << 8 | length; length 0: no such code)
// or, for longer codes, a second-level table (offset << 8 | 0x40 | its bits).

typedef struct Vlc {
    int32_t *tab;
    int bits;
} Vlc;

#define VLC_BAD (-32768)

static bool vlc_build(Vlc *v, const Mpeg2Code *const *lists, const int *firsts, int nlists, int bits)
{
    uint32_t codes[160];
    int lens[160], values[160], n = 0;
    for (int l = 0; l < nlists; l++)
        for (int i = firsts[l]; lists[l][i].code && n < 160; i++) {
            uint32_t c = 0;
            int len = 0;
            for (const char *s = lists[l][i].code; *s; s++)
                if (*s == '0' || *s == '1') {
                    c = c << 1 | (uint32_t)(*s - '0');
                    len++;
                }
            codes[n] = c;
            lens[n] = len;
            values[n++] = lists[l][i].value;
        }
    // Size: the first level, plus a second level per prefix that has longer codes.
    int sub_bits[1024] = { 0 };
    for (int i = 0; i < n; i++)
        if (lens[i] > bits) {
            int prefix = (int)(codes[i] >> (lens[i] - bits));
            sub_bits[prefix] = RT_MAX(sub_bits[prefix], lens[i] - bits);
        }
    int total = 1 << bits;
    int offset[1024];
    for (int p = 0; p < (1 << bits); p++) {
        offset[p] = total;
        if (sub_bits[p])
            total += 1 << sub_bits[p];
    }
    v->tab = rt_alloc((size_t)total * sizeof(int32_t));
    if (!v->tab)
        return false;
    v->bits = bits;
    for (int p = 0; p < (1 << bits); p++)
        if (sub_bits[p])
            v->tab[p] = offset[p] << 8 | 0x40 | sub_bits[p];
    for (int i = 0; i < n; i++) {
        int32_t entry;
        if (lens[i] <= bits) {
            entry = (int32_t)((uint32_t)values[i] << 8) | lens[i];
            int spread = bits - lens[i];
            for (uint32_t k = 0; k < (1u << spread); k++)
                v->tab[(codes[i] << spread) | k] = entry;
        } else {
            int prefix = (int)(codes[i] >> (lens[i] - bits)), sb = sub_bits[prefix], rest = lens[i] - bits;
            uint32_t low = codes[i] & ((1u << rest) - 1);
            entry = (int32_t)((uint32_t)values[i] << 8) | rest;
            int spread = sb - rest;
            for (uint32_t k = 0; k < (1u << spread); k++)
                v->tab[offset[prefix] + ((low << spread) | k)] = entry;
        }
    }
    return true;
}

static inline int vlc_read(Br *b, const Vlc *v)
{
    int32_t e = v->tab[br_peek(b, v->bits)];
    if (e & 0x40) {
        br_skip(b, v->bits);
        e = v->tab[(e >> 8) + (int32_t)br_peek(b, e & 31)];
    }
    if (!(e & 31))
        return VLC_BAD;
    br_skip(b, e & 31);
    return e >> 8;
}

static struct {
    bool ready;
    Vlc mba, mbtype[5], cbp, motion, dmv, dc[2], dct_first, dct0, dct1;
    double idct[8][8]; // c[freq][time] of the reference IDCT
} T;

static bool tables_init(void)
{
    if (T.ready)
        return true;
    const int zero = 0, shared = MPEG2_DCT0_SHARED;
#define BUILD(v, list, bits) vlc_build(&(v), (const Mpeg2Code *const[]){ list }, &zero, 1, bits)
    bool ok = BUILD(T.mba, mpeg2_mba, 8) && BUILD(T.mbtype[PIC_I], mpeg2_mbtype_i, 6)
           && BUILD(T.mbtype[PIC_P], mpeg2_mbtype_p, 6) && BUILD(T.mbtype[PIC_B], mpeg2_mbtype_b, 6)
           && BUILD(T.mbtype[PIC_D], mpeg2_mbtype_d, 6) && BUILD(T.cbp, mpeg2_cbp, 9) && BUILD(T.motion, mpeg2_motion, 8)
           && BUILD(T.dmv, mpeg2_dmv, 2) && BUILD(T.dc[0], mpeg2_dc_luma, 9) && BUILD(T.dc[1], mpeg2_dc_chroma, 10)
           && BUILD(T.dct0, mpeg2_dct0, 10);
#undef BUILD
    // The first coefficient of a non-intra block: "1" is (0, 1), there's no end of block.
    static const Mpeg2Code first[] = { { "1", RL(0, 1) }, { NULL, 0 } };
    const Mpeg2Code *const fl[] = { first, mpeg2_dct0 };
    const int ff[] = { 0, 2 };
    ok = ok && vlc_build(&T.dct_first, fl, ff, 2, 10);
    const Mpeg2Code *const tl[] = { mpeg2_dct1, mpeg2_dct0 };
    const int tf[] = { 0, shared };
    ok = ok && vlc_build(&T.dct1, tl, tf, 2, 10);
    if (!ok)
        return false;
    static const uint64_t bits[8][8] = MPEG2_IDCT_MATRIX; // doubles, as bit patterns
    memcpy(T.idct, bits, sizeof(T.idct));
    T.ready = true;
    return true;
}

// ---------------------------------------------------------------------------
// The reference IDCT (13818-2 Annex A; mpeg2decode's idctref.c): a separable
// double-precision matrix product, each output the sum of eight products in
// order, rounded with floor(x + 0.5) and clipped to [-256, 255]. Rows and
// columns of zeros are skipped: adding a zero product changes no sum. SSE2
// computes two outputs at a time with the same operations.

static void idct_ref(int16_t *blk, int rows)
{
    __m128d tmp[8][4];
    uint8_t row_used[8];
    for (int i = 0; i < 8; i++) { // horizontal pass: tmp[i][j] = sum_k c[k][j] * blk[i][k]
        row_used[i] = 0;
        if (!(rows >> i & 1))
            continue;
        __m128d acc[4] = { _mm_setzero_pd(), _mm_setzero_pd(), _mm_setzero_pd(), _mm_setzero_pd() };
        for (int k = 0; k < 8; k++) {
            int v = blk[8 * i + k];
            if (!v)
                continue;
            __m128d b = _mm_set1_pd((double)v);
            for (int j = 0; j < 4; j++)
                acc[j] = _mm_add_pd(acc[j], _mm_mul_pd(_mm_loadu_pd(&T.idct[k][2 * j]), b));
            row_used[i] = 1;
        }
        for (int j = 0; j < 4; j++)
            tmp[i][j] = acc[j];
    }
    for (int i = 0; i < 8; i++) { // vertical pass: out[i][j] = sum_k c[k][i] * tmp[k][j]
        __m128d acc[4] = { _mm_setzero_pd(), _mm_setzero_pd(), _mm_setzero_pd(), _mm_setzero_pd() };
        for (int k = 0; k < 8; k++) {
            if (!row_used[k])
                continue;
            __m128d c = _mm_set1_pd(T.idct[k][i]);
            for (int j = 0; j < 4; j++)
                acc[j] = _mm_add_pd(acc[j], _mm_mul_pd(c, tmp[k][j]));
        }
        double out[8];
        for (int j = 0; j < 4; j++)
            _mm_storeu_pd(out + 2 * j, acc[j]);
        for (int j = 0; j < 8; j++) {
            double x = out[j] + 0.5;
            int v = (int)x; // floor: truncation, less one for negative non-integers
            if ((double)v > x)
                v--;
            blk[8 * i + j] = (int16_t)(v < -256 ? -256 : v > 255 ? 255 : v);
        }
    }
}

// ---------------------------------------------------------------------------
// Frames

typedef struct Frame {
    uint8_t *mem;
    uint8_t *plane[3];
    int mb_width, mb_height, stride[3]; // its geometry: a new sequence may differ
    int chroma;                         // chroma_format: 1 4:2:0, 2 4:2:2
    int width, height;                  // to show
    int type;                           // of its first field
    bool progressive, tff, rff, damaged;
    int fields;
    int64_t pts;
    bool shown;                         // handed out for display (or queued)
} Frame;

struct Mpeg2Decoder {
    Mpeg2Info info;
    bool have_seq, mpeg2;

    // Sequence
    int width, height, mb_width, mb_height; // mb_height: of the frame
    int stride[3];
    int chroma_format, mb_chroma; // 1 4:2:0, 2 4:2:2: the sequence's, and the one the geometry is for
    int frame_rate_code, frame_rate_n, frame_rate_d, aspect, display_w, display_h;
    bool progressive_seq;
    uint8_t intra_q[64], inter_q[64]; // raster order
    uint8_t chroma_intra_q[64], chroma_inter_q[64]; // 4:2:2's chroma blocks' (6.3.11)
    bool closed_gop, broken_link;
    int dropped_fields; // of the pictures dropped since mpeg2_dropped_fields last asked
    bool seq_dirty; // sizes and Mpeg2Info need working out before the next picture
    int bit_rate_value;

    // Picture
    int type, structure, temporal_reference;
    int f_code[2][2]; // [forward/backward][horizontal/vertical]
    bool full_pel[2];
    int dc_precision;
    bool tff, frame_pred_frame_dct, concealment, q_scale_type, intra_vlc, alt_scan, rff, progressive_frame;
    bool in_picture, skip_picture, second_field, field_pending;
    int64_t pts;
    bool pts_used;

    // Frames: references (older and newer anchor), the current one, the display queue
    Frame frames[MAX_FRAMES];
    Frame *older, *newer, *cur;
    Frame *queue[4];
    int queue_count;
    bool need_i; // after a reset: until an I picture

    // Slice and macroblock state
    int qscale;
    int dc_pred[3];
    int pmv[2][2][2]; // [r][s][t]
    int mv[2][2][2];  // vectors of the current macroblock, [r][s][t]
    int field_sel[2][2];
    int dmvector[2];
    int prev_type, prev_motion; // the macroblock before, for skipped ones in B pictures
    bool damaged;
    uint8_t *mb_done; // macroblocks of the picture decoded so far (for concealment)
    int mb_done_size;

    // Picture data with padding
    uint8_t *data;
    size_t data_cap;

    int16_t blk[8][64];
};

static void free_frames(Mpeg2Decoder *d)
{
    for (int i = 0; i < MAX_FRAMES; i++) {
        rt_free(d->frames[i].mem);
        d->frames[i].mem = NULL;
    }
    d->older = d->newer = d->cur = NULL;
    d->queue_count = 0;
}

Mpeg2Decoder *mpeg2_create(void)
{
    if (!tables_init())
        return NULL;
    Mpeg2Decoder *d = rt_alloc(sizeof(*d));
    if (d)
        d->need_i = true;
    return d;
}

void mpeg2_destroy(Mpeg2Decoder *d)
{
    if (!d)
        return;
    free_frames(d);
    rt_free(d->data);
    rt_free(d->mb_done);
    rt_free(d);
}

void mpeg2_reset(Mpeg2Decoder *d)
{
    d->older = d->newer = d->cur = NULL;
    d->queue_count = 0;
    d->in_picture = d->field_pending = d->second_field = false;
    d->need_i = true;
    d->dropped_fields = 0;
    for (int i = 0; i < MAX_FRAMES; i++)
        d->frames[i].shown = true;
}

int mpeg2_dropped_fields(Mpeg2Decoder *d)
{
    int n = d->dropped_fields;
    d->dropped_fields = 0;
    return n;
}

const Mpeg2Info *mpeg2_info(const Mpeg2Decoder *d)
{
    return d->have_seq ? &d->info : NULL;
}

static bool frame_in_use(const Mpeg2Decoder *d, const Frame *f)
{
    if (f == d->older || f == d->newer || f == d->cur)
        return true;
    for (int i = 0; i < d->queue_count; i++)
        if (d->queue[i] == f)
            return true;
    return false;
}

static Frame *frame_get(Mpeg2Decoder *d)
{
    for (int i = 0; i < MAX_FRAMES; i++) {
        Frame *f = &d->frames[i];
        if (frame_in_use(d, f))
            continue;
        if (f->mem && (f->mb_width != d->mb_width || f->mb_height != d->mb_height || f->chroma != d->mb_chroma)) {
            rt_free(f->mem);
            f->mem = NULL;
        }
        if (!f->mem) {
            size_t luma = (size_t)d->stride[0] * (size_t)(d->mb_height * 16);
            size_t chroma = (size_t)d->stride[1] * (size_t)(d->mb_height * (d->mb_chroma == 2 ? 16 : 8));
            f->mem = rt_alloc(luma + 2 * chroma);
            if (!f->mem)
                return NULL;
            f->plane[0] = f->mem;
            f->plane[1] = f->mem + luma;
            f->plane[2] = f->plane[1] + chroma;
            f->mb_width = d->mb_width;
            f->mb_height = d->mb_height;
            f->chroma = d->mb_chroma;
            memcpy(f->stride, d->stride, sizeof(f->stride));
        }
        f->width = d->width;
        f->height = d->height;
        return f;
    }
    return NULL;
}

static void queue_push(Mpeg2Decoder *d, Frame *f)
{
    if (f && !f->shown && d->queue_count < 4) {
        f->shown = true;
        d->queue[d->queue_count++] = f;
    }
}

// ---------------------------------------------------------------------------
// Headers (6.2.2, 6.2.3)

static void load_matrix(Br *b, uint8_t *q)
{
    for (int i = 0; i < 64; i++)
        q[mpeg2_scan[0][i]] = (uint8_t)br_get(b, 8);
}

static bool sequence_header(Mpeg2Decoder *d, Br *b)
{
    int w = (int)br_get(b, 12), h = (int)br_get(b, 12);
    d->aspect = (int)br_get(b, 4);
    d->frame_rate_code = (int)br_get(b, 4);
    d->bit_rate_value = (int)br_get(b, 18);
    br_skip(b, 1 + 10 + 1); // marker, vbv_buffer_size, constrained_parameters_flag
    if (br_get(b, 1)) // the chroma matrices are reset to the same (6.3.3)
        load_matrix(b, d->intra_q);
    else
        memcpy(d->intra_q, mpeg2_default_intra_q, 64);
    if (br_get(b, 1))
        load_matrix(b, d->inter_q);
    else
        memset(d->inter_q, 16, 64);
    memcpy(d->chroma_intra_q, d->intra_q, 64);
    memcpy(d->chroma_inter_q, d->inter_q, 64);
    if (!w || !h || w > 4096 || h > 4096 || d->frame_rate_code < 1 || d->frame_rate_code > 8)
        return false;
    bool resize = w != d->width || h != d->height || !d->have_seq;
    d->width = w;
    d->height = h;
    d->mpeg2 = false; // until a sequence extension says otherwise
    d->progressive_seq = true;
    d->chroma_format = 1;
    d->frame_rate_n = d->frame_rate_d = 0;
    d->display_w = d->display_h = 0;
    d->info.matrix = 0;
    d->seq_dirty = true;
    if (resize) { // a new size: the references go, frames waiting to be shown stay
        d->older = d->newer = d->cur = NULL;
        d->need_i = true;
        d->in_picture = d->field_pending = false;
    }
    d->have_seq = true;
    return true;
}

// Sizes and the Mpeg2Info that depend on whether this is MPEG-2.
static void sequence_done(Mpeg2Decoder *d)
{
    int mbw = (d->width + 15) / 16;
    int mbh = d->mpeg2 && !d->progressive_seq ? 2 * ((d->height + 31) / 32) : (d->height + 15) / 16;
    if (mbw != d->mb_width || mbh != d->mb_height || d->chroma_format != d->mb_chroma) {
        d->older = d->newer = d->cur = NULL;
        d->need_i = true;
        d->mb_width = mbw;
        d->mb_height = mbh;
        d->mb_chroma = d->chroma_format;
        d->stride[0] = (mbw * 16 + 31) & ~31;
        d->stride[1] = d->stride[2] = (mbw * 8 + 31) & ~31;
    }
    d->info.bit_rate = (int)RT_MIN((int64_t)d->bit_rate_value * 400, (int64_t)INT32_MAX);
    static const int rates[9][2] = { { 0, 1 }, { 24000, 1001 }, { 24, 1 }, { 25, 1 }, { 30000, 1001 },
                                     { 30, 1 }, { 50, 1 }, { 60000, 1001 }, { 60, 1 } };
    Mpeg2Info *in = &d->info;
    in->mpeg1 = !d->mpeg2;
    in->width = d->width;
    in->height = d->height;
    in->frame_rate_num = rates[d->frame_rate_code][0] * (d->frame_rate_n + 1);
    in->frame_rate_den = rates[d->frame_rate_code][1] * (d->frame_rate_d + 1);
    in->progressive_sequence = d->progressive_seq;
    in->chroma_format = d->chroma_format;
    in->sar_num = in->sar_den = 0;
    if (!d->mpeg2) {
        // MPEG-1 pel aspect ratio: a pel's height over its width, x 10000
        static const int pel[16] = { 0,     10000, 6735,  7031,  7615,  8055,  8437,  8935,
                                     9157,  9815,  10255, 10695, 10950, 11575, 12015, 0 };
        if (pel[d->aspect]) {
            in->sar_num = 10000;
            in->sar_den = pel[d->aspect];
        }
    } else if (d->aspect == 1) {
        in->sar_num = in->sar_den = 1;
    } else if (d->aspect >= 2 && d->aspect <= 4) {
        // A display aspect ratio, of the display size if given
        static const int dar[5][2] = { { 0, 0 }, { 1, 1 }, { 4, 3 }, { 16, 9 }, { 221, 100 } };
        int dw = d->display_w ? d->display_w : d->width, dh = d->display_h ? d->display_h : d->height;
        in->sar_num = dar[d->aspect][0] * dh;
        in->sar_den = dar[d->aspect][1] * dw;
    }
}

static void extension(Mpeg2Decoder *d, Br *b, bool after_picture)
{
    int id = (int)br_get(b, 4);
    switch (id) {
    case 1: // sequence extension
        if (after_picture)
            break;
        d->mpeg2 = true;
        d->info.profile_level = (int)br_get(b, 8);
        d->progressive_seq = br_get(b, 1);
        d->chroma_format = (int)br_get(b, 2);
        if (d->chroma_format != 1 && d->chroma_format != 2) { // 4:2:0 and 4:2:2 (4:4:4 is in no profile)
            d->chroma_format = 1;
            d->have_seq = false;
        }
        d->width |= (int)br_get(b, 2) << 12;
        d->height |= (int)br_get(b, 2) << 12;
        d->bit_rate_value |= (int)br_get(b, 12) << 18;
        br_skip(b, 1 + 8 + 1); // marker, vbv_buffer_size_extension, low_delay
        d->frame_rate_n = (int)br_get(b, 2);
        d->frame_rate_d = (int)br_get(b, 5);
        break;
    case 2: // sequence display extension
        if (after_picture)
            break;
        br_skip(b, 3); // video_format
        if (br_get(b, 1)) {
            br_skip(b, 16); // colour_primaries, transfer_characteristics
            d->info.matrix = (int)br_get(b, 8);
        }
        d->display_w = (int)br_get(b, 14);
        br_skip(b, 1);
        d->display_h = (int)br_get(b, 14);
        break;
    case 3: // quant matrix extension: a luma matrix loaded is the chroma one too, until one of its own (6.3.11)
        if (br_get(b, 1)) {
            load_matrix(b, d->intra_q);
            memcpy(d->chroma_intra_q, d->intra_q, 64);
        }
        if (br_get(b, 1)) {
            load_matrix(b, d->inter_q);
            memcpy(d->chroma_inter_q, d->inter_q, 64);
        }
        if (br_get(b, 1))
            load_matrix(b, d->chroma_intra_q);
        if (br_get(b, 1))
            load_matrix(b, d->chroma_inter_q);
        break;
    case 8: // picture coding extension
        if (!after_picture)
            break;
        d->f_code[0][0] = (int)br_get(b, 4);
        d->f_code[0][1] = (int)br_get(b, 4);
        d->f_code[1][0] = (int)br_get(b, 4);
        d->f_code[1][1] = (int)br_get(b, 4);
        d->dc_precision = (int)br_get(b, 2);
        d->structure = (int)br_get(b, 2);
        d->tff = br_get(b, 1);
        d->frame_pred_frame_dct = br_get(b, 1);
        d->concealment = br_get(b, 1);
        d->q_scale_type = br_get(b, 1);
        d->intra_vlc = br_get(b, 1);
        d->alt_scan = br_get(b, 1);
        d->rff = br_get(b, 1);
        br_skip(b, 1); // chroma_420_type
        d->progressive_frame = br_get(b, 1);
        break;
    }
}

static void picture_header(Mpeg2Decoder *d, Br *b)
{
    d->temporal_reference = (int)br_get(b, 10);
    d->type = (int)br_get(b, 3);
    br_skip(b, 16); // vbv_delay
    d->full_pel[0] = d->full_pel[1] = false;
    d->f_code[0][0] = d->f_code[0][1] = d->f_code[1][0] = d->f_code[1][1] = 1;
    if (d->type == PIC_P || d->type == PIC_B) {
        d->full_pel[0] = br_get(b, 1);
        d->f_code[0][0] = d->f_code[0][1] = (int)br_get(b, 3);
    }
    if (d->type == PIC_B) {
        d->full_pel[1] = br_get(b, 1);
        d->f_code[1][0] = d->f_code[1][1] = (int)br_get(b, 3);
    }
    // MPEG-1's fixed values; a picture coding extension overrides them
    d->dc_precision = 0;
    d->structure = FRAME_PICTURE;
    d->tff = false;
    d->frame_pred_frame_dct = true;
    d->concealment = d->q_scale_type = d->intra_vlc = d->alt_scan = d->rff = false;
    d->progressive_frame = true;
}

// ---------------------------------------------------------------------------
// Prediction (7.6)

// A w x h block (luma 16 or chroma 8 wide) predicted from the field or frame
// `src` (stride ss, sw x sh samples) at half-sample position (hx, hy) into
// dst; avg: averaged with what dst holds (the second of two predictions).
static void mc_block(uint8_t *dst, int ds, const uint8_t *src, int ss, int sw, int sh, int hx, int hy, int w, int h,
                     bool avg)
{
    int x = hx >> 1, y = hy >> 1, fx = hx & 1, fy = hy & 1;
    uint8_t edge[17 * 17];
    if (x < 0 || y < 0 || x + w + fx > sw || y + h + fy > sh) { // outside the picture (damaged streams): clamp
        for (int r = 0; r < h + fy; r++) {
            int yy = RT_CLAMP(y + r, 0, sh - 1);
            for (int c = 0; c < w + fx; c++)
                edge[r * 17 + c] = src[(size_t)yy * ss + RT_CLAMP(x + c, 0, sw - 1)];
        }
        src = edge;
        ss = 17;
    } else {
        src += (size_t)y * ss + x;
    }
    for (int r = 0; r < h; r++) {
        const uint8_t *s = src + (size_t)r * ss, *t = s + ss;
        uint8_t *o = dst + (size_t)r * ds;
        int x2 = 0;
        if (w >= 8) { // SSE2: pavgb is (a + b + 1) >> 1; the four-sample case corrects pavgb's double rounding
            __m128i one = _mm_set1_epi8(1);
            for (; x2 + 8 <= w; x2 += 8) {
                __m128i a = _mm_loadl_epi64((const __m128i *)(s + x2)), p;
                if (!fx && !fy) {
                    p = a;
                } else if (fx && !fy) {
                    p = _mm_avg_epu8(a, _mm_loadl_epi64((const __m128i *)(s + x2 + 1)));
                } else if (!fx) {
                    p = _mm_avg_epu8(a, _mm_loadl_epi64((const __m128i *)(t + x2)));
                } else {
                    __m128i zero = _mm_setzero_si128();
                    __m128i b = _mm_loadl_epi64((const __m128i *)(s + x2 + 1));
                    __m128i c = _mm_loadl_epi64((const __m128i *)(t + x2)), e = _mm_loadl_epi64((const __m128i *)(t + x2 + 1));
                    __m128i sum = _mm_add_epi16(_mm_add_epi16(_mm_unpacklo_epi8(a, zero), _mm_unpacklo_epi8(b, zero)),
                                                _mm_add_epi16(_mm_unpacklo_epi8(c, zero), _mm_unpacklo_epi8(e, zero)));
                    sum = _mm_srli_epi16(_mm_add_epi16(sum, _mm_set1_epi16(2)), 2);
                    p = _mm_packus_epi16(sum, sum);
                    (void)one;
                }
                if (avg)
                    p = _mm_avg_epu8(p, _mm_loadl_epi64((const __m128i *)(o + x2)));
                _mm_storel_epi64((__m128i *)(o + x2), p);
            }
        }
        for (; x2 < w; x2++) {
            int v;
            if (!fx && !fy)
                v = s[x2];
            else if (fx && !fy)
                v = (s[x2] + s[x2 + 1] + 1) >> 1;
            else if (!fx)
                v = (s[x2] + t[x2] + 1) >> 1;
            else
                v = (s[x2] + s[x2 + 1] + t[x2] + t[x2 + 1] + 2) >> 2;
            o[x2] = (uint8_t)(avg ? (o[x2] + v + 1) >> 1 : v);
        }
    }
}

// One prediction of a w x h luma area (and its chroma) at macroblock-relative
// (x, y) of the picture being decoded, from `ref` with half-sample vector
// (mvx, mvy). `ref_field`: -1 for frame prediction, else the field (0 top,
// 1 bottom) of `ref` to read; `dst_field` likewise for the lines written in a
// frame picture (field pictures write their own field only). Coordinates are
// in the units of what's read and written: field lines for fields.
static void predict(Mpeg2Decoder *d, const Frame *ref, int ref_field, int dst_field, int x, int y, int w, int h, int mvx,
                    int mvy, bool avg)
{
    Frame *cur = d->cur;
    int lines = d->mb_height * 16; // of the frame
    for (int c = 0; c < 3; c++) {
        int sx = c ? 1 : 0, sy = c && d->mb_chroma == 1 ? 1 : 0; // chroma: half width; 4:2:0's half height
        int ss = d->stride[c], sw = (d->mb_width * 16) >> sx, shh = lines >> sy;
        const uint8_t *src = ref->plane[c];
        uint8_t *dst = cur->plane[c];
        int ds = ss;
        if (ref_field >= 0) {
            src += ref_field * ss;
            ss *= 2;
            shh /= 2;
        }
        if (dst_field >= 0) {
            dst += dst_field * ds;
            ds *= 2;
        }
        int vx = mvx, vy = mvy;
        if (sx) // chroma: half the vector where the samples are half as dense, rounded toward zero (7.6.3.7)
            vx /= 2;
        if (sy)
            vy /= 2;
        int bx = x >> sx, by = y >> sy;
        mc_block(dst + (size_t)by * ds + bx, ds, src, ss, sw, shh, (bx << 1) + vx, (by << 1) + vy, w >> sx, h >> sy, avg);
    }
}

// The reference field of the current field picture for `sel` (0 top, 1
// bottom): the second field of a P frame reads its first field from the
// frame being decoded (7.6.4: "the most recently decoded" field of that parity).
static const Frame *field_ref(const Mpeg2Decoder *d, const Frame *ref, int sel)
{
    if (d->second_field && d->type == PIC_P && sel != d->structure - 1)
        return d->cur;
    return ref;
}

// Dual-prime's derived vectors for the opposite parity (7.6.3.6).
static void dual_prime(const Mpeg2Decoder *d, int mvx, int mvy, int dmv[2][2])
{
    if (d->structure == FRAME_PICTURE) {
        int m_top = d->tff ? 1 : 3, m_bot = d->tff ? 3 : 1; // field distances
        dmv[0][0] = ((mvx * m_top + (mvx > 0)) >> 1) + d->dmvector[0]; // top field from the bottom reference field
        dmv[0][1] = ((mvy * m_top + (mvy > 0)) >> 1) + d->dmvector[1] - 1;
        dmv[1][0] = ((mvx * m_bot + (mvx > 0)) >> 1) + d->dmvector[0]; // bottom field from the top reference field
        dmv[1][1] = ((mvy * m_bot + (mvy > 0)) >> 1) + d->dmvector[1] + 1;
    } else {
        dmv[0][0] = ((mvx + (mvx > 0)) >> 1) + d->dmvector[0];
        dmv[0][1] = ((mvy + (mvy > 0)) >> 1) + d->dmvector[1] + (d->structure == TOP_FIELD ? -1 : 1);
    }
}

// Motion compensation of the macroblock at (mbx, mby) (in the picture's own rows) from its vectors.
static void motion_compensate(Mpeg2Decoder *d, int mbx, int mby, int type, int motion)
{
    int x = mbx * 16, y = mby * 16;
    bool avg = false;
    for (int s = 0; s < 2; s++) {
        if (!(type & (s ? MB_BACKWARD : MB_FORWARD)))
            continue;
        const Frame *ref = s ? d->newer : (d->type == PIC_B ? d->older : d->newer);
        if (!ref) // a B picture after a seek into an open GOP: use what there is
            ref = s ? d->older : d->newer;
        if (!ref)
            ref = d->cur;
        if (d->structure == FRAME_PICTURE) {
            switch (motion) {
            case MC_FRAME:
                predict(d, ref, -1, -1, x, y, 16, 16, d->mv[0][s][0], d->mv[0][s][1], avg);
                break;
            case MC_FIELD: // each field of the macroblock from a reference field
                predict(d, ref, d->field_sel[0][s], 0, x, y >> 1, 16, 8, d->mv[0][s][0], d->mv[0][s][1], avg);
                predict(d, ref, d->field_sel[1][s], 1, x, y >> 1, 16, 8, d->mv[1][s][0], d->mv[1][s][1], avg);
                break;
            case MC_DUAL: {
                int dmv[2][2];
                dual_prime(d, d->mv[0][s][0], d->mv[0][s][1], dmv);
                for (int f = 0; f < 2; f++) { // same parity, then averaged with the opposite parity
                    predict(d, ref, f, f, x, y >> 1, 16, 8, d->mv[0][s][0], d->mv[0][s][1], false);
                    predict(d, ref, 1 - f, f, x, y >> 1, 16, 8, dmv[f][0], dmv[f][1], true);
                }
            } break;
            }
        } else {
            int field = d->structure - 1;
            switch (motion) {
            case MC_FIELD:
                predict(d, field_ref(d, ref, d->field_sel[0][s]), d->field_sel[0][s], field, x, y, 16, 16,
                        d->mv[0][s][0], d->mv[0][s][1], avg);
                break;
            case MC_16X8:
                for (int h = 0; h < 2; h++)
                    predict(d, field_ref(d, ref, d->field_sel[h][s]), d->field_sel[h][s], field, x, y + 8 * h, 16, 8,
                            d->mv[h][s][0], d->mv[h][s][1], avg);
                break;
            case MC_DUAL: {
                int dmv[2][2];
                dual_prime(d, d->mv[0][s][0], d->mv[0][s][1], dmv);
                predict(d, field_ref(d, ref, field), field, field, x, y, 16, 16, d->mv[0][s][0], d->mv[0][s][1], false);
                predict(d, field_ref(d, ref, 1 - field), 1 - field, field, x, y, 16, 16, dmv[0][0], dmv[0][1], true);
            } break;
            }
        }
        avg = true;
    }
}

// ---------------------------------------------------------------------------
// Macroblocks (6.2.5, 7.2-7.6)

// motion_vector(r, s): both components into d->mv[r][s], with PMV prediction (7.6.3.1).
static bool motion_vector(Mpeg2Decoder *d, Br *b, int r, int s, bool field_in_frame, bool dmv)
{
    for (int t = 0; t < 2; t++) {
        int code = vlc_read(b, &T.motion);
        if (code == VLC_BAD)
            return false;
        if (code && br_get(b, 1))
            code = -code;
        int r_size = d->f_code[s][t] - 1;
        int residual = (r_size > 0 && code) ? (int)br_get(b, r_size) : 0;
        if (dmv) {
            d->dmvector[t] = vlc_read(b, &T.dmv);
            if (d->dmvector[t] == VLC_BAD)
                return false;
        }
        int f = 1 << r_size, low = -16 * f, high = 16 * f - 1, range = 32 * f;
        int delta = code;
        if (r_size > 0 && code) {
            delta = ((code < 0 ? -code : code) - 1) * f + residual + 1;
            if (code < 0)
                delta = -delta;
        }
        int pred = d->pmv[r][s][t];
        bool half_vertical = field_in_frame && t == 1; // field vectors in frame pictures: PMV holds frame units
        if (half_vertical)
            pred >>= 1;
        if (!d->mpeg2 && d->full_pel[s])
            pred >>= 1;
        int v = pred + delta;
        if (v < low)
            v += range;
        if (v > high)
            v -= range;
        d->pmv[r][s][t] = half_vertical ? v * 2 : (!d->mpeg2 && d->full_pel[s]) ? v * 2 : v;
        d->mv[r][s][t] = (!d->mpeg2 && d->full_pel[s]) ? v * 2 : v;
    }
    return true;
}

static bool motion_vectors(Mpeg2Decoder *d, Br *b, int s, int motion)
{
    bool frame_pic = d->structure == FRAME_PICTURE;
    int count = 1;
    bool field_format = !frame_pic, dmv = motion == MC_DUAL;
    if (frame_pic && motion == MC_FIELD) {
        count = 2;
        field_format = true;
    } else if (frame_pic && motion == MC_DUAL) {
        field_format = true;
    } else if (!frame_pic && motion == MC_16X8) {
        count = 2;
    }
    if (count == 1) {
        if (field_format && !dmv)
            d->field_sel[0][s] = (int)br_get(b, 1);
        if (!motion_vector(d, b, 0, s, field_format && frame_pic, dmv))
            return false;
        d->pmv[1][s][0] = d->pmv[0][s][0];
        d->pmv[1][s][1] = d->pmv[0][s][1];
    } else {
        for (int r = 0; r < 2; r++) {
            d->field_sel[r][s] = (int)br_get(b, 1);
            if (!motion_vector(d, b, r, s, frame_pic, false))
                return false;
        }
    }
    return true;
}

// One block's coefficients, dequantised (7.4) into blk (raster order).
// Returns a bit per row with non-zero coefficients, or -1 if the data is bad.
static int block(Mpeg2Decoder *d, Br *b, int i, bool intra, int16_t *blk)
{
    const uint8_t *scan = mpeg2_scan[d->alt_scan];
    int cc = i < 4 ? 0 : 1 + ((i - 4) & 1); // colour component: Cb and Cr blocks take turns
    bool cq = cc && d->mb_chroma == 2;     // 4:2:2's chroma blocks use the chroma matrices
    const uint8_t *qm = intra ? (cq ? d->chroma_intra_q : d->intra_q) : (cq ? d->chroma_inter_q : d->inter_q);
    int qs = d->qscale, rows = 0, pos = 0;
    int32_t sum = 0;
    const Vlc *tab = &T.dct0;
    if (intra) {
        int size = vlc_read(b, &T.dc[cc ? 1 : 0]);
        if (size == VLC_BAD)
            return -1;
        int diff = 0;
        if (size) {
            diff = (int)br_get(b, size);
            if (diff < (1 << (size - 1)))
                diff -= (1 << size) - 1;
        }
        d->dc_pred[cc] += diff;
        int dc = d->mpeg2 ? d->dc_pred[cc] << (3 - d->dc_precision) : d->dc_pred[cc] << 3;
        blk[0] = (int16_t)dc;
        sum = dc;
        rows = dc ? 1 : 0;
        pos = 1;
        if (d->type == PIC_D)
            return rows;
        if (d->mpeg2 && d->intra_vlc)
            tab = &T.dct1;
    } else {
        tab = &T.dct_first;
    }
    for (;;) {
        int e = vlc_read(b, tab);
        tab = (intra && d->mpeg2 && d->intra_vlc) ? &T.dct1 : &T.dct0;
        if (e == VLC_BAD || br_over(b))
            return -1;
        if (e == DCT_EOB)
            break;
        int run, level;
        if (e == DCT_ESC) {
            run = (int)br_get(b, 6);
            if (d->mpeg2) {
                level = (int)br_get(b, 12);
                if (level >= 2048)
                    level -= 4096;
                if (!level || level == -2048)
                    return -1;
            } else {
                level = (int)br_get(b, 8);
                if (level == 0)
                    level = (int)br_get(b, 8);
                else if (level == 128)
                    level = (int)br_get(b, 8) - 256;
                else if (level > 128)
                    level -= 256;
                if (!level)
                    return -1;
            }
        } else {
            run = e >> 8;
            level = e & 255;
            if (br_get(b, 1))
                level = -level;
        }
        pos += run;
        if (pos > 63)
            return -1;
        int j = scan[pos++];
        int mag = level < 0 ? -level : level, val;
        if (d->mpeg2) {
            val = intra ? (mag * qs * qm[j]) >> 4 : ((2 * mag + 1) * qs * qm[j]) >> 5;
            if (level < 0)
                val = -val;
            val = val > 2047 ? 2047 : val < -2048 ? -2048 : val;
            sum += val;
        } else { // MPEG-1: odd values only ('oddification'), then saturation
            val = intra ? (mag * qs * qm[j]) >> 3 : ((2 * mag + 1) * qs * qm[j]) >> 4;
            if (val)
                val = (val - 1) | 1;
            val = level < 0 ? (val > 2048 ? -2048 : -val) : (val > 2047 ? 2047 : val);
        }
        blk[j] = (int16_t)val;
#ifdef MPEG2_TEST
        if (TRACING)
            rt_log("  blk %d: run %d level %d -> [%d] = %d (qs %d w %d)", i, run, level, j, val, qs, qm[j]);
#endif
        if (val)
            rows |= 1 << (j >> 3);
    }
    if (d->mpeg2 && !(sum & 1)) { // mismatch control (7.4.4)
        blk[63] ^= 1;
        rows |= 0x80;
    }
    return rows;
}

// The residual of block i added to (or, intra, put at) its place in the current picture.
static void put_block(Mpeg2Decoder *d, int i, int mbx, int mby, bool field_dct, bool intra, int16_t *blk, int rows)
{
    Frame *cur = d->cur;
    int c = i < 4 ? 0 : 1 + ((i - 4) & 1), stride = d->stride[c];
    uint8_t *p = cur->plane[c];
    int x, y, step = stride;
    if (d->structure != FRAME_PICTURE) { // field pictures write their field's lines
        p += (d->structure - 1) * stride;
        step = stride * 2;
    }
    if (c == 0) {
        x = mbx * 16 + (i & 1) * 8;
        if (field_dct) { // field DCT: the block is every other line of the macroblock
            y = mby * 16 + (i >> 1);
            p += (size_t)y * step + x;
            step *= 2;
        } else {
            y = mby * 16 + (i >> 1) * 8;
            p += (size_t)y * step + x;
        }
    } else if (d->mb_chroma == 2) { // 4:2:2: the Cb and Cr blocks above (4, 5), then below (6, 7), field DCT too
        int k = (i - 4) >> 1;
        x = mbx * 8;
        if (field_dct) {
            y = mby * 16 + k;
            p += (size_t)y * step + x;
            step *= 2;
        } else {
            y = mby * 16 + k * 8;
            p += (size_t)y * step + x;
        }
    } else {
        x = mbx * 8;
        y = mby * 8;
        p += (size_t)y * step + x;
    }
#ifdef MPEG2_TEST
    if (TRACING) {
        char line[600];
        int n = 0;
        for (int k = 0; k < 64; k++)
            n += rt_snprintf(line + n, sizeof(line) - (size_t)n, "%d,", blk[k]);
        rt_log("  coef %d rows %x: %s", i, rows, line);
    }
#endif
    if (rows)
        idct_ref(blk, rows);
#ifdef MPEG2_TEST
    if (TRACING) {
        char line[600];
        int n = 0;
        for (int k = 0; k < 64; k++)
            n += rt_snprintf(line + n, sizeof(line) - (size_t)n, "%d,", blk[k]);
        rt_log("  idct %d: %s", i, line);
    }
#endif
    for (int r = 0; r < 8; r++, p += step) {
        const int16_t *s = blk + 8 * r;
        if (intra) {
            for (int k = 0; k < 8; k++) {
                int v = s[k] + 128;
                p[k] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
            }
        } else if (rows) {
            for (int k = 0; k < 8; k++) {
                int v = s[k] + p[k];
                p[k] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
            }
        }
    }
    memset(blk, 0, 64 * sizeof(int16_t));
}

static void reset_dc(Mpeg2Decoder *d)
{
    d->dc_pred[0] = d->dc_pred[1] = d->dc_pred[2] = 0; // the reference decoder's: 128 << precision comes back after the IDCT
}

static void reset_pmv(Mpeg2Decoder *d)
{
    memset(d->pmv, 0, sizeof(d->pmv));
}

// A skipped macroblock (7.6.6): frame prediction in frame pictures, field
// prediction from the field of the same parity in field pictures. P
// pictures predict from the same place; B pictures in the directions of the
// macroblock before, with the motion vector predictors as their vectors
// (whatever motion type that macroblock had).
static void skipped_macroblock(Mpeg2Decoder *d, int mbx, int mby)
{
    d->mb_done[mby * d->mb_width + mbx] = 1;
    reset_dc(d);
    int type = MB_FORWARD;
    if (d->type == PIC_P) {
        reset_pmv(d);
        memset(d->mv, 0, sizeof(d->mv));
    } else {
        type = d->prev_type & (MB_FORWARD | MB_BACKWARD);
        for (int s = 0; s < 2; s++) {
            d->mv[0][s][0] = d->pmv[0][s][0];
            d->mv[0][s][1] = d->pmv[0][s][1];
        }
    }
    if (d->structure == FRAME_PICTURE) {
        motion_compensate(d, mbx, mby, type, MC_FRAME);
    } else {
        d->field_sel[0][0] = d->field_sel[0][1] = d->structure - 1;
        motion_compensate(d, mbx, mby, type, MC_FIELD);
    }
}

static bool macroblock(Mpeg2Decoder *d, Br *b, int mbx, int mby)
{
#ifdef MPEG2_TEST
    mpeg2_test_cur_mb = mby * d->mb_width + mbx;
#endif
    int type = vlc_read(b, &T.mbtype[d->type]);
    if (type == VLC_BAD)
        return false;
    bool frame_pic = d->structure == FRAME_PICTURE;
    int motion = frame_pic ? MC_FRAME : MC_FIELD;
    if (type & (MB_FORWARD | MB_BACKWARD)) {
        if (frame_pic) {
            if (!d->frame_pred_frame_dct) {
                static const int frame_types[4] = { -1, MC_FIELD, MC_FRAME, MC_DUAL };
                motion = frame_types[br_get(b, 2)];
            }
        } else {
            static const int field_types[4] = { -1, MC_FIELD, MC_16X8, MC_DUAL };
            motion = field_types[br_get(b, 2)];
        }
        if (motion < 0)
            return false;
    }
    bool field_dct = false;
    if (frame_pic && !d->frame_pred_frame_dct && (type & (MB_INTRA | MB_PATTERN)))
        field_dct = br_get(b, 1);
    if (type & MB_QUANT) {
        int code = (int)br_get(b, 5);
        d->qscale = d->mpeg2 ? (d->q_scale_type ? mpeg2_nonlinear_q[code] : code * 2) : code;
    }
    bool intra = type & MB_INTRA;
    if (intra) {
        if (d->concealment) { // concealment vectors: parsed and remembered, not used
            if (!motion_vectors(d, b, 0, frame_pic ? MC_FRAME : MC_FIELD))
                return false;
            br_skip(b, 1); // marker
        } else {
            reset_pmv(d);
        }
    } else {
        reset_dc(d);
        if (type & MB_FORWARD) {
            if (!motion_vectors(d, b, 0, motion))
                return false;
        }
        if (type & MB_BACKWARD) {
            if (!motion_vectors(d, b, 1, motion))
                return false;
        }
        if (d->type == PIC_P && !(type & MB_FORWARD)) { // P without motion: a zero vector from the same place
            reset_pmv(d);
            memset(d->mv, 0, sizeof(d->mv));
            motion = frame_pic ? MC_FRAME : MC_FIELD;
            d->field_sel[0][0] = frame_pic ? 0 : d->structure - 1;
            type |= MB_FORWARD;
        }
    }
    int blocks = d->mb_chroma == 2 ? 8 : 6;
    int cbp = intra ? (1 << blocks) - 1 : 0;
    if (type & MB_PATTERN) {
        cbp = vlc_read(b, &T.cbp);
        if (cbp == VLC_BAD)
            return false;
        if (blocks == 8) // coded_block_pattern_1: blocks 6 and 7
            cbp = cbp << 2 | (int)br_get(b, 2);
    }
    if (!intra)
        motion_compensate(d, mbx, mby, type, motion);
    for (int i = 0; i < blocks; i++) {
        if (!(cbp & (1 << (blocks - 1 - i))))
            continue;
        int rows = block(d, b, i, intra, d->blk[i]);
        if (rows < 0) {
            memset(d->blk[i], 0, sizeof(d->blk[i]));
            return false;
        }
        put_block(d, i, mbx, mby, field_dct, intra, d->blk[i], rows);
    }
    if (d->type == PIC_D)
        br_skip(b, 1); // end_of_macroblock
    d->mb_done[mby * d->mb_width + mbx] = 1;
    d->prev_type = type;
    d->prev_motion = motion;
    return true;
}

// slice(): its macroblocks up to the next start code (6.2.4, 6.2.5).
static void slice(Mpeg2Decoder *d, Br *b, int code)
{
    int rows = d->structure == FRAME_PICTURE ? d->mb_height : d->mb_height / 2;
    int row = code - 1;
    if (d->height > 2800)
        row += (int)br_get(b, 3) << 7;
    int qcode = (int)br_get(b, 5);
    d->qscale = d->mpeg2 ? (d->q_scale_type ? mpeg2_nonlinear_q[qcode] : qcode * 2) : qcode;
    if (d->mpeg2 && br_peek(b, 1)) { // intra_slice_flag, intra_slice, reserved_bits
        br_skip(b, 1 + 1 + 7);
    }
    while (br_get(b, 1)) // extra_bit_slice, extra_information_slice
        br_skip(b, 8);
    if (row >= rows) {
        d->damaged = true;
        return;
    }
    reset_dc(d);
    reset_pmv(d);
    int addr = row * d->mb_width - 1, total = rows * d->mb_width;
    bool first = true;
    for (;;) {
        int inc = 0;
        for (;;) {
            int v = vlc_read(b, &T.mba);
            if (v == VLC_BAD || br_over(b)) {
#ifdef MPEG2_TEST
                rt_log("pic %d slice row %d: bad address increment after mb %d (bits %08x)", mpeg2_test_cur_pic, row, addr,
                       br_peek(b, 32));
#endif
                d->damaged = true;
                return;
            }
            if (v == 35) // stuffing
                continue;
            if (v == 34) { // escape
                inc += 33;
                continue;
            }
            inc += v;
            break;
        }
        if (!first) {
            for (int k = 1; k < inc && addr + k < total; k++) // skipped macroblocks
                skipped_macroblock(d, (addr + k) % d->mb_width, (addr + k) / d->mb_width);
        } else if (d->type == PIC_B) {
            d->prev_type = 0;
        }
        addr += inc;
        first = false;
        if (addr >= total || !macroblock(d, b, addr % d->mb_width, addr / d->mb_width)) {
#ifdef MPEG2_TEST
            rt_log("pic %d type %d slice row %d: macroblock %d failed (total %d)", mpeg2_test_cur_pic, d->type, row, addr,
                   total);
#endif
            d->damaged = true;
            return;
        }
        // The slice ends where the next start code begins: 23 zero bits. (Or with the picture's last macroblock:
        // IMX in QuickTime pads each picture with zeros, after bits of its encoder's that aren't any.)
        if (br_over(b) || !br_peek(b, 23) || addr == total - 1)
            return;
    }
}

// ---------------------------------------------------------------------------
// Pictures and display order (6.1.1.11)

static void picture_begin(Mpeg2Decoder *d)
{
    d->in_picture = true;
    d->skip_picture = true;
    d->damaged = false;
    if (d->have_seq && d->seq_dirty) {
        sequence_done(d);
        d->seq_dirty = false;
    }
    if (!d->have_seq || !d->mb_width)
        return;
    if (d->type < PIC_I || d->type > PIC_D || (d->type == PIC_D && d->mpeg2))
        return;
    if (!d->mpeg2) {
        d->structure = FRAME_PICTURE;
        d->progressive_frame = true;
    }
    if (d->structure < 1)
        return;
    // A second field: the other parity than the field waiting.
    bool second = d->field_pending && d->structure != FRAME_PICTURE && d->cur
               && d->structure != (d->cur->tff ? TOP_FIELD : BOTTOM_FIELD);
    if (d->field_pending && !second) { // the first field's partner never came: show it as it is
        d->field_pending = false;
        if (d->cur && d->cur->type != PIC_B && !d->need_i) {
            queue_push(d, d->newer);
            d->older = d->newer;
            d->newer = d->cur;
        } else if (d->cur) {
            queue_push(d, d->cur);
        }
        d->cur = NULL;
    }
    d->second_field = second;
    if (d->type == PIC_I || d->type == PIC_D) // D pictures stand alone too
        d->need_i = false;
    if (d->need_i)
        return;
    if ((d->type == PIC_P && !d->newer && !second)
        || (d->type == PIC_B && !second && (!d->newer || (!d->older && !d->closed_gop && !d->broken_link)))) {
        // (B: the frame before it was never decoded, a seek into an open GOP)
        d->dropped_fields += d->progressive_seq && d->mpeg2 ? (d->rff ? (d->tff ? 6 : 4) : 2) : (d->rff ? 3 : 2);
        return;
    }
    if (!second) {
        d->cur = frame_get(d);
        if (!d->cur)
            return;
        Frame *f = d->cur;
        f->type = d->type;
        f->progressive = d->progressive_frame;
        f->tff = d->structure == FRAME_PICTURE ? d->tff : d->structure == TOP_FIELD;
        f->rff = d->rff;
        f->damaged = false;
        f->shown = false;
        f->fields = d->progressive_seq && d->mpeg2 ? (d->rff ? (d->tff ? 6 : 4) : 2) : (d->rff ? 3 : 2);
        f->pts = d->pts_used ? MPEG2_NO_PTS : d->pts;
        d->pts_used = true;
    }
    int mbs = d->mb_width * d->mb_height;
    if (d->mb_done_size < mbs) {
        rt_free(d->mb_done);
        d->mb_done = rt_alloc((size_t)mbs);
        d->mb_done_size = d->mb_done ? mbs : 0;
        if (!d->mb_done)
            return;
    }
    memset(d->mb_done, 0, (size_t)mbs);
    d->skip_picture = false;
#ifdef MPEG2_TEST
    mpeg2_test_cur_pic++;
    rt_log("picture type %d structure %d second %d dcprec %d qst %d ivlc %d alt %d conceal %d fpfd %d pf %d tff %d rff %d fcode %d%d%d%d",
           d->type, d->structure, d->second_field, d->dc_precision, d->q_scale_type, d->intra_vlc, d->alt_scan,
           d->concealment, d->frame_pred_frame_dct, d->progressive_frame, d->tff, d->rff, d->f_code[0][0], d->f_code[0][1],
           d->f_code[1][0], d->f_code[1][1]);
#endif
}

// Macroblocks a damaged picture never got are copied from the same place in
// the nearest reference picture (or left grey without one).
static void conceal(Mpeg2Decoder *d)
{
    const Frame *ref = d->type == PIC_B ? (d->newer ? d->newer : d->older) : d->newer;
    if (ref == d->cur)
        ref = NULL;
    int rows = d->structure == FRAME_PICTURE ? d->mb_height : d->mb_height / 2;
    for (int mby = 0; mby < rows; mby++)
        for (int mbx = 0; mbx < d->mb_width; mbx++) {
            if (d->mb_done[mby * d->mb_width + mbx])
                continue;
            for (int c = 0; c < 3; c++) {
                int n = c ? 8 : 16, rows_n = c && d->mb_chroma == 1 ? 8 : 16, stride = d->stride[c], step = stride, off = 0;
                if (d->structure != FRAME_PICTURE) {
                    off = (d->structure - 1) * stride;
                    step = 2 * stride;
                }
                size_t at = (size_t)off + (size_t)(mby * rows_n) * step + (size_t)(mbx * n);
                for (int y = 0; y < rows_n; y++) {
                    uint8_t *dst = d->cur->plane[c] + at + (size_t)y * step;
                    if (ref)
                        memcpy(dst, ref->plane[c] + at + (size_t)y * step, (size_t)n);
                    else
                        memset(dst, 128, (size_t)n);
                }
            }
        }
}

static void picture_end(Mpeg2Decoder *d)
{
    if (!d->in_picture)
        return;
    d->in_picture = false;
    if (d->skip_picture || !d->cur)
        return;
    if (d->damaged)
        conceal(d);
    d->cur->damaged |= d->damaged;
    if (d->structure != FRAME_PICTURE && !d->second_field) {
        d->field_pending = true; // half a frame: its other field comes next
        return;
    }
    d->field_pending = false;
    Frame *f = d->cur;
    d->cur = NULL;
    if (f->type == PIC_B) {
        queue_push(d, f);
    } else {
        queue_push(d, d->newer); // the anchor before is shown once the next anchor is decoded
        d->older = d->newer;
        d->newer = f;
    }
}

bool mpeg2_decode(Mpeg2Decoder *d, const uint8_t *data, size_t size, int64_t pts)
{
    if (size > ((size_t)1 << 28))
        return false;
    if (d->data_cap < size + PADDING) {
        rt_free(d->data);
        d->data_cap = size + PADDING + size / 2;
        d->data = rt_alloc(d->data_cap);
        if (!d->data) {
            d->data_cap = 0;
            return false;
        }
    }
    memcpy(d->data, data, size);
    memset(d->data + size, 0, PADDING);
    d->pts = pts;
    d->pts_used = pts == MPEG2_NO_PTS;
    // The queue's frames were taken by mpeg2_output: they may be reused now.
    bool any = false, after_picture = false;
    size_t i = 0;
    while (i + 3 < size) {
        if (d->data[i] || d->data[i + 1] || d->data[i + 2] != 1) {
            i++;
            continue;
        }
        int code = d->data[i + 3];
        size_t start = i + 4, next = start;
        while (next + 2 < size && (d->data[next] || d->data[next + 1] || d->data[next + 2] != 1))
            next++;
        if (next + 2 >= size)
            next = size;
        Br b = { d->data, start * 8, next * 8 };
        if (code >= 0x01 && code <= 0xaf) {
            if (!d->in_picture) // the slices of a picture whose header came in an earlier piece
                picture_begin(d);
            if (!d->skip_picture) {
                slice(d, &b, code);
                any = true;
            }
        } else {
            switch (code) {
            case 0x00: // picture
                picture_end(d);
                picture_header(d, &b);
                after_picture = true;
                // the coding extension comes before the first slice: begin there
                d->in_picture = false;
                d->skip_picture = true;
                break;
            case 0xb3: // sequence header
                picture_end(d);
                if (sequence_header(d, &b))
                    any = true;
                after_picture = false;
                break;
            case 0xb5:
                extension(d, &b, after_picture);
                break;
            case 0xb8: { // group of pictures
                picture_end(d);
                br_skip(&b, 25);
                d->closed_gop = br_get(&b, 1);
                d->broken_link = br_get(&b, 1);
                after_picture = false;
            } break;
            case 0xb7: // sequence end: show what's held; the next sequence starts afresh
                picture_end(d);
                queue_push(d, d->newer);
                d->older = d->newer = NULL;
                break;
            }
        }
        i = next;
    }
    picture_end(d);
    return any;
}

bool mpeg2_output(Mpeg2Decoder *d, Mpeg2Picture *out, bool flush)
{
    if (!d->queue_count && flush) {
        if (d->field_pending && d->cur) { // a lone first field at the end
            d->field_pending = false;
            Frame *f = d->cur;
            d->cur = NULL;
            if (f->type == PIC_B) {
                queue_push(d, f);
            } else {
                queue_push(d, d->newer);
                d->older = d->newer;
                d->newer = f;
            }
        }
        if (!d->queue_count)
            queue_push(d, d->newer);
    }
    if (!d->queue_count)
        return false;
    Frame *f = d->queue[0];
    for (int i = 1; i < d->queue_count; i++)
        d->queue[i - 1] = d->queue[i];
    d->queue_count--;
    memset(out, 0, sizeof(*out));
    for (int c = 0; c < 3; c++) {
        out->plane[c] = f->plane[c];
        out->stride[c] = f->stride[c];
    }
    out->width = f->width;
    out->height = f->height;
    out->chroma_format = f->chroma;
    out->type = f->type;
    out->progressive = f->progressive;
    out->top_field_first = f->tff;
    out->fields = f->fields;
    out->pts = f->pts;
    out->damaged = f->damaged;
    return true;
}

#ifdef MPEG2_TEST
// Test hook: decode one DCT code from 32 bits (table 0 zero, 1 one, 2 first non-intra); *len gets its length.
int mpeg2_test_dct(int table, uint32_t bits, int *len)
{
    if (!tables_init())
        return VLC_BAD;
    uint8_t buf[16] = { (uint8_t)(bits >> 24), (uint8_t)(bits >> 16), (uint8_t)(bits >> 8), (uint8_t)bits };
    Br b = { buf, 0, 32 };
    int v = vlc_read(&b, table == 0 ? &T.dct0 : table == 1 ? &T.dct1 : &T.dct_first);
    *len = (int)b.pos;
    return v;
}
#endif
