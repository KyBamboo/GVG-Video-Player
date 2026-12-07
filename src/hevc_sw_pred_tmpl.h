// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// hevc_sw_pred_tmpl.h - the sample code of hevc_sw_pred.c, included once per
// sample size: BD 8 for 8-bit pictures (bytes), BD 16 for deeper ones
// (16-bit words, the bit depth read from the decoder at run time).

#if BD == 8
#define pixel uint8_t
#define DEPTH(bd) 8
#define CLIP(v) clip_pixel(v)
#else
#define pixel uint16_t
#define DEPTH(bd) (bd)
#define CLIP(v) clip_hbd(v, max)
#endif
#define CAT_(a, b) a##_##b
#define CAT(a, b) CAT_(a, b)
#define FN(x) CAT(x, BD)

// ---------------------------------------------------------------------------
// Intra prediction (8.4.4.2)

static void FN(intra_predict)(HevcSw *d, int c_idx, int x0, int y0, int log2, int mode)
{
    int n = 1 << log2, sx = c_idx ? d->sx : 0, sy = c_idx ? d->sy : 0;
    int bits = DEPTH(d->bd[c_idx ? 1 : 0]), max = (1 << bits) - 1;
    (void)max;
    HevcSwFrame *f = d->cur;
    int stride = f->stride[c_idx];
    pixel *plane = (pixel *)f->plane[c_idx];
    int xl = x0 << sx, yl = y0 << sy;
    bool constrained = d->pps->constrained_intra_pred;

    // Reference samples (8.4.4.2.2): left[-1..2n-1] and top[-1..2n-1], [-1] is the corner.
    pixel left_buf[129], top_buf[129];
    bool left_ok[129], top_ok[129];
    pixel *left = left_buf + 1, *top = top_buf + 1;
    bool *lok = left_ok + 1, *tok = top_ok + 1;
    // Availability comes per 4x4 luma block: this many component samples down and across.
    int unit_y = 4 >> sy, unit_x = 4 >> sx;
    int count = 0;
    bool a = sw_available(d, xl, yl, xl - 1, yl - 1); // the corner
    if (a && constrained)
        a = (d->bflags[sw_idx4(d, xl - 1, yl - 1)] & BF_INTRA) != 0;
    lok[-1] = tok[-1] = a;
    if (a) {
        left[-1] = top[-1] = plane[(size_t)(y0 - 1) * stride + x0 - 1];
        count++;
    }
    for (int i = 0; i < 2 * n; i += unit_y) { // left column
        int yn = (y0 + i) << sy;
        a = sw_available(d, xl, yl, xl - 1, yn);
        if (a && constrained)
            a = (d->bflags[sw_idx4(d, xl - 1, yn)] & BF_INTRA) != 0;
        for (int k = 0; k < unit_y; k++) {
            lok[i + k] = a;
            if (a) {
                left[i + k] = plane[(size_t)(y0 + i + k) * stride + x0 - 1];
                count++;
            }
        }
    }
    for (int i = 0; i < 2 * n; i += unit_x) { // top row
        int xn = (x0 + i) << sx;
        a = sw_available(d, xl, yl, xn, yl - 1);
        if (a && constrained)
            a = (d->bflags[sw_idx4(d, xn, yl - 1)] & BF_INTRA) != 0;
        for (int k = 0; k < unit_x; k++) {
            tok[i + k] = a;
            if (a) {
                top[i + k] = plane[(size_t)(y0 - 1) * stride + x0 + i + k];
                count++;
            }
        }
    }

    // Substitution: walk from the bottom of the left column up to the corner,
    // then along the top row, filling gaps from the previous sample.
    if (!count) {
        for (int i = -1; i < 2 * n; i++)
            left[i] = top[i] = (pixel)(1 << (bits - 1));
    } else {
        if (!lok[2 * n - 1]) {
            pixel v = 0;
            bool found = false;
            for (int i = 2 * n - 1; i >= -1 && !found; i--)
                if (lok[i]) {
                    v = left[i];
                    found = true;
                }
            for (int i = 0; i < 2 * n && !found; i++)
                if (tok[i]) {
                    v = top[i];
                    found = true;
                }
            left[2 * n - 1] = v;
        }
        for (int i = 2 * n - 2; i >= -1; i--)
            if (!lok[i])
                left[i] = left[i + 1];
        top[-1] = left[-1];
        for (int i = 0; i < 2 * n; i++)
            if (!tok[i])
                top[i] = top[i - 1];
    }

    // Filtering (8.4.4.2.3): luma, and chroma in 4:4:4; never with intra_smoothing_disabled_flag.
    if ((c_idx == 0 || d->chroma == 3) && !d->sps->intra_smoothing_disabled && mode != 1 && n != 4) {
        int dist = RT_MIN(iabs(mode - 26), iabs(mode - 10));
        int threshold = n == 8 ? 7 : n == 16 ? 1 : 0;
        if (dist > threshold) {
            pixel fl_buf[129], ft_buf[129];
            pixel *fl = fl_buf + 1, *ft = ft_buf + 1;
            int flat = 1 << (bits - 5);
            if (d->sps->strong_intra_smoothing && c_idx == 0 && n == 32
                && iabs(left[-1] + top[2 * n - 1] - 2 * top[n - 1]) < flat
                && iabs(left[-1] + left[2 * n - 1] - 2 * left[n - 1]) < flat) {
                fl[-1] = ft[-1] = left[-1];
                for (int i = 0; i < 63; i++) {
                    fl[i] = (pixel)(((63 - i) * left[-1] + (i + 1) * left[63] + 32) >> 6);
                    ft[i] = (pixel)(((63 - i) * top[-1] + (i + 1) * top[63] + 32) >> 6);
                }
                fl[63] = left[63];
                ft[63] = top[63];
            } else {
                fl[-1] = ft[-1] = (pixel)((left[0] + 2 * left[-1] + top[0] + 2) >> 2);
                for (int i = 0; i < 2 * n - 1; i++) {
                    fl[i] = (pixel)((left[i + 1] + 2 * left[i] + left[i - 1] + 2) >> 2);
                    ft[i] = (pixel)((top[i + 1] + 2 * top[i] + top[i - 1] + 2) >> 2);
                }
                fl[2 * n - 1] = left[2 * n - 1];
                ft[2 * n - 1] = top[2 * n - 1];
            }
            memcpy(left_buf, fl_buf, (size_t)(2 * n + 1) * sizeof(pixel));
            memcpy(top_buf, ft_buf, (size_t)(2 * n + 1) * sizeof(pixel));
        }
    }

    pixel *dst = plane + (size_t)y0 * stride + x0;
    if (mode == 0) { // planar
        for (int y = 0; y < n; y++)
            for (int x = 0; x < n; x++)
                dst[y * stride + x] = (pixel)(((n - 1 - x) * left[y] + (x + 1) * top[n] + (n - 1 - y) * top[x]
                                               + (y + 1) * left[n] + n) >> (log2 + 1));
        return;
    }
    if (mode == 1) { // DC
        int sum = n;
        for (int i = 0; i < n; i++)
            sum += left[i] + top[i];
        int dc = sum >> (log2 + 1);
        for (int y = 0; y < n; y++) {
#if BD == 8
            memset(dst + y * stride, dc, (size_t)n);
#else
            for (int x = 0; x < n; x++)
                dst[y * stride + x] = (pixel)dc;
#endif
        }
        if (c_idx == 0 && n < 32) {
            dst[0] = (pixel)((left[0] + 2 * dc + top[0] + 2) >> 2);
            for (int x = 1; x < n; x++)
                dst[x] = (pixel)((top[x] + 3 * dc + 2) >> 2);
            for (int y = 1; y < n; y++)
                dst[y * stride] = (pixel)((left[y] + 3 * dc + 2) >> 2);
        }
        return;
    }

    // Angular: build the projected reference array ref[-n..2n].
    int angle = intra_angle[mode];
    pixel ref_buf[3 * 64 + 1];
    pixel *ref = ref_buf + 64;
    bool vertical = mode >= 18;
    const pixel *main_ref = vertical ? top : left, *side_ref = vertical ? left : top;
    for (int x = 0; x <= n; x++)
        ref[x] = main_ref[x - 1];
    if (angle < 0) {
        int last = (n * angle) >> 5;
        if (last < -1)
            for (int x = last; x <= -1; x++)
                ref[x] = side_ref[-1 + ((x * inv_angle[mode] + 128) >> 8)];
    } else {
        for (int x = n + 1; x <= 2 * n; x++)
            ref[x] = main_ref[x - 1];
    }
    for (int j = 0; j < n; j++) { // j runs along the prediction direction's "depth"
        int pos = (j + 1) * angle, idx = pos >> 5, frac = pos & 31;
        for (int i = 0; i < n; i++) {
            int v = frac ? ((32 - frac) * ref[i + idx + 1] + frac * ref[i + idx + 2] + 16) >> 5 : ref[i + idx + 1];
            if (vertical)
                dst[j * stride + i] = (pixel)v;
            else
                dst[i * stride + j] = (pixel)v;
        }
    }
    // Edge filters, luma only; off in lossless CUs with implicit RDPCM (disableIntraBoundaryFilter).
    if (c_idx == 0 && n < 32 && !(d->cu_bypass && d->sps->implicit_rdpcm)) {
        if (mode == 26)
            for (int y = 0; y < n; y++)
                dst[y * stride] = CLIP(top[0] + ((left[y] - left[-1]) >> 1));
        else if (mode == 10)
            for (int x = 0; x < n; x++)
                dst[x] = CLIP(left[0] + ((top[x] - top[-1]) >> 1));
    }
}

// ---------------------------------------------------------------------------
// Motion compensation

// Interpolate a w x h block at integer position (xi, yi) with fraction (fx, fy)
// using `taps`-tap filters. Output is 14-bit (8.5.3.3.3).
static void FN(interpolate)(const pixel *plane, int stride, int pw, int ph, int xi, int yi, int w, int h, int fx,
                            int fy, int taps, const int8_t *hf, const int8_t *vf, int16_t *out, int bd)
{
    int half = taps / 2 - 1; // taps before the sample
    int bw = w + taps - 1, bh = h + taps - 1;
    pixel block[(64 + 7) * (64 + 7)];
    const pixel *src;
    int ss;
    int x0 = xi - half, y0 = yi - half;
    if (x0 >= 0 && y0 >= 0 && x0 + bw <= pw && y0 + bh <= ph) {
        src = plane + (size_t)y0 * stride + x0;
        ss = stride;
    } else { // reference outside the picture: clamp coordinates (8-228)
        for (int r = 0; r < bh; r++) {
            int y = RT_CLAMP(y0 + r, 0, ph - 1);
            for (int c = 0; c < bw; c++)
                block[r * bw + c] = plane[(size_t)y * stride + RT_CLAMP(x0 + c, 0, pw - 1)];
        }
        src = block;
        ss = bw;
    }

#if BD == 8
    (void)bd;
    if (!fx && !fy) {
        for (int y = 0; y < h; y++) {
            const uint8_t *s = src + (y + half) * ss + half;
            int16_t *o = out + y * w;
            for (int x = 0; x < w; x++)
                o[x] = (int16_t)(s[x] << 6);
        }
        return;
    }
    // SSE2, 8 outputs at a time; scalar tails for widths that aren't a multiple of 8.
    // 8-bit input times these taps stays within int16, so the first pass is
    // exact in 16 bits; the second pass accumulates in 32 bits.
    __m128i zero = _mm_setzero_si128(), hc[8], vc16[8], vc32[4];
    for (int i = 0; i < taps; i++) {
        hc[i] = _mm_set1_epi16(hf[i]);
        vc16[i] = _mm_set1_epi16(vf[i]);
    }
    for (int i = 0; i < taps; i += 2)
        vc32[i / 2] = _mm_set1_epi32((int32_t)((uint16_t)vf[i] | ((uint32_t)(uint16_t)vf[i + 1] << 16)));

    int16_t tmp[(64 + 7) * 64];
    int rows = fy ? bh : h; // horizontal pass: all rows the vertical pass needs
    const uint8_t *hsrc = fy ? src : src + half * ss;
    if (fx) {
        int16_t *dst = fy ? tmp : out;
        for (int r = 0; r < rows; r++) {
            const uint8_t *s = hsrc + r * ss;
            int16_t *o = dst + r * w;
            int x = 0;
            for (; x + 8 <= w; x += 8) {
                __m128i acc = _mm_setzero_si128();
                for (int i = 0; i < taps; i++)
                    acc = _mm_add_epi16(acc, _mm_mullo_epi16(_mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(s + x + i)), zero), hc[i]));
                _mm_storeu_si128((__m128i *)(o + x), acc);
            }
            for (; x < w; x++) {
                int sum = 0;
                for (int i = 0; i < taps; i++)
                    sum += hf[i] * s[x + i];
                o[x] = (int16_t)sum;
            }
        }
        if (!fy)
            return;
    }
    // Vertical pass: from 8-bit samples (no horizontal fraction) or from tmp.
    for (int y = 0; y < h; y++) {
        int16_t *o = out + y * w;
        int x = 0;
        if (!fx) {
            const uint8_t *s = src + y * ss + half;
            for (; x + 8 <= w; x += 8) {
                __m128i acc = _mm_setzero_si128();
                for (int i = 0; i < taps; i++)
                    acc = _mm_add_epi16(acc, _mm_mullo_epi16(_mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(s + x + i * ss)), zero), vc16[i]));
                _mm_storeu_si128((__m128i *)(o + x), acc);
            }
            for (; x < w; x++) {
                int sum = 0;
                for (int i = 0; i < taps; i++)
                    sum += vf[i] * s[x + i * ss];
                o[x] = (int16_t)sum;
            }
        } else {
            const int16_t *t = tmp + y * w;
            for (; x + 8 <= w; x += 8) {
                __m128i lo = _mm_setzero_si128(), hi = _mm_setzero_si128();
                for (int i = 0; i < taps; i += 2) {
                    __m128i r0 = _mm_loadu_si128((const __m128i *)(t + x + i * w));
                    __m128i r1 = _mm_loadu_si128((const __m128i *)(t + x + (i + 1) * w));
                    lo = _mm_add_epi32(lo, _mm_madd_epi16(_mm_unpacklo_epi16(r0, r1), vc32[i / 2]));
                    hi = _mm_add_epi32(hi, _mm_madd_epi16(_mm_unpackhi_epi16(r0, r1), vc32[i / 2]));
                }
                _mm_storeu_si128((__m128i *)(o + x), _mm_packs_epi32(_mm_srai_epi32(lo, 6), _mm_srai_epi32(hi, 6)));
            }
            for (; x < w; x++) {
                int sum = 0;
                for (int i = 0; i < taps; i++)
                    sum += vf[i] * t[x + i * w];
                o[x] = (int16_t)(sum >> 6);
            }
        }
    }
#else
    // shift1 = Min(4, BitDepth - 8), shift2 = 6, shift3 = Max(2, 14 - BitDepth).
    // SSE2, 8 outputs at a time: samples of up to 12 bits fit int16, and
    // pmaddwd sums them against pairs of taps in 32 bits; the results fit
    // int16 again once shifted (the 14-bit intermediates of 8.5.3.3.3).
    int shift1 = RT_MIN(4, bd - 8), shift3 = RT_MAX(2, 14 - bd);
    __m128i sh1 = _mm_cvtsi32_si128(shift1);
    if (!fx && !fy) {
        __m128i sh3 = _mm_cvtsi32_si128(shift3);
        for (int y = 0; y < h; y++) {
            const pixel *s = src + (y + half) * ss + half;
            int16_t *o = out + y * w;
            int x = 0;
            for (; x + 8 <= w; x += 8)
                _mm_storeu_si128((__m128i *)(o + x), _mm_sll_epi16(_mm_loadu_si128((const __m128i *)(s + x)), sh3));
            for (; x < w; x++)
                o[x] = (int16_t)(s[x] << shift3);
        }
        return;
    }
    __m128i hp[4], vp[4]; // taps i and i + 1 as int16 pairs
    for (int i = 0; i < taps; i += 2) {
        hp[i / 2] = _mm_set1_epi32((int32_t)((uint16_t)hf[i] | ((uint32_t)(uint16_t)hf[i + 1] << 16)));
        vp[i / 2] = _mm_set1_epi32((int32_t)((uint16_t)vf[i] | ((uint32_t)(uint16_t)vf[i + 1] << 16)));
    }
    int16_t tmp[(64 + 7) * 64];
    if (fx) {
        int rows = fy ? bh : h; // horizontal pass: all rows the vertical pass needs
        const pixel *hsrc = fy ? src : src + half * ss;
        int16_t *dst = fy ? tmp : out;
        for (int r = 0; r < rows; r++) {
            const pixel *s = hsrc + r * ss;
            int16_t *o = dst + r * w;
            int x = 0;
            for (; x + 8 <= w; x += 8) {
                __m128i lo = _mm_setzero_si128(), hi = _mm_setzero_si128();
                for (int i = 0; i < taps; i += 2) {
                    __m128i a = _mm_loadu_si128((const __m128i *)(s + x + i));
                    __m128i b = _mm_loadu_si128((const __m128i *)(s + x + i + 1));
                    lo = _mm_add_epi32(lo, _mm_madd_epi16(_mm_unpacklo_epi16(a, b), hp[i / 2]));
                    hi = _mm_add_epi32(hi, _mm_madd_epi16(_mm_unpackhi_epi16(a, b), hp[i / 2]));
                }
                _mm_storeu_si128((__m128i *)(o + x), _mm_packs_epi32(_mm_sra_epi32(lo, sh1), _mm_sra_epi32(hi, sh1)));
            }
            for (; x < w; x++) {
                int sum = 0;
                for (int i = 0; i < taps; i++)
                    sum += hf[i] * s[x + i];
                o[x] = (int16_t)(sum >> shift1);
            }
        }
        if (!fy)
            return;
    }
    // Vertical pass: from the samples (no horizontal fraction, >> shift1) or from tmp (>> 6).
    for (int y = 0; y < h; y++) {
        int16_t *o = out + y * w;
        int x = 0;
        if (!fx) {
            const pixel *s = src + y * ss + half;
            for (; x + 8 <= w; x += 8) {
                __m128i lo = _mm_setzero_si128(), hi = _mm_setzero_si128();
                for (int i = 0; i < taps; i += 2) {
                    __m128i a = _mm_loadu_si128((const __m128i *)(s + x + i * ss));
                    __m128i b = _mm_loadu_si128((const __m128i *)(s + x + (i + 1) * ss));
                    lo = _mm_add_epi32(lo, _mm_madd_epi16(_mm_unpacklo_epi16(a, b), vp[i / 2]));
                    hi = _mm_add_epi32(hi, _mm_madd_epi16(_mm_unpackhi_epi16(a, b), vp[i / 2]));
                }
                _mm_storeu_si128((__m128i *)(o + x), _mm_packs_epi32(_mm_sra_epi32(lo, sh1), _mm_sra_epi32(hi, sh1)));
            }
            for (; x < w; x++) {
                int sum = 0;
                for (int i = 0; i < taps; i++)
                    sum += vf[i] * s[x + i * ss];
                o[x] = (int16_t)(sum >> shift1);
            }
        } else {
            const int16_t *t = tmp + y * w;
            for (; x + 8 <= w; x += 8) {
                __m128i lo = _mm_setzero_si128(), hi = _mm_setzero_si128();
                for (int i = 0; i < taps; i += 2) {
                    __m128i r0 = _mm_loadu_si128((const __m128i *)(t + x + i * w));
                    __m128i r1 = _mm_loadu_si128((const __m128i *)(t + x + (i + 1) * w));
                    lo = _mm_add_epi32(lo, _mm_madd_epi16(_mm_unpacklo_epi16(r0, r1), vp[i / 2]));
                    hi = _mm_add_epi32(hi, _mm_madd_epi16(_mm_unpackhi_epi16(r0, r1), vp[i / 2]));
                }
                _mm_storeu_si128((__m128i *)(o + x), _mm_packs_epi32(_mm_srai_epi32(lo, 6), _mm_srai_epi32(hi, 6)));
            }
            for (; x < w; x++) {
                int sum = 0;
                for (int i = 0; i < taps; i++)
                    sum += vf[i] * t[x + i * w];
                o[x] = (int16_t)(sum >> 6);
            }
        }
    }
#endif
}

// Weighted sample prediction (8.5.3.3.4) into the picture.
static void FN(store_prediction)(HevcSw *d, int c_idx, int x0, int y0, int w, int h, const MvField *mv)
{
    HevcSwFrame *f = d->cur;
    pixel *dst = (pixel *)f->plane[c_idx] + (size_t)y0 * f->stride[c_idx] + x0;
    int stride = f->stride[c_idx];
    const int16_t *p0 = d->inter[0], *p1 = d->inter[1];
    const HevcSliceHeader *sh = d->sh;
    bool bi = mv->pred == PF_BI;
    int l = (mv->pred & PF_L0) ? 0 : 1;
    int bits = DEPTH(d->bd[c_idx ? 1 : 0]), max = (1 << bits) - 1;
    int shift1 = 14 - bits; // 6 at 8 bits
    (void)max;

    if (!sh->weighted) {
        const int16_t *p = l ? p1 : p0;
#if BD == 8
        __m128i r32 = _mm_set1_epi16(32), r64 = _mm_set1_epi32(64);
        for (int y = 0; y < h; y++) {
            int x = 0;
            for (; x + 8 <= w; x += 8) {
                int i = y * w + x;
                __m128i v;
                if (bi) { // (p0 + p1 + 64) >> 7 needs 17 bits: sign-extend to 32
                    __m128i a = _mm_loadu_si128((const __m128i *)(p0 + i)), b = _mm_loadu_si128((const __m128i *)(p1 + i));
                    __m128i lo = _mm_add_epi32(_mm_srai_epi32(_mm_unpacklo_epi16(a, a), 16), _mm_srai_epi32(_mm_unpacklo_epi16(b, b), 16));
                    __m128i hi = _mm_add_epi32(_mm_srai_epi32(_mm_unpackhi_epi16(a, a), 16), _mm_srai_epi32(_mm_unpackhi_epi16(b, b), 16));
                    v = _mm_packs_epi32(_mm_srai_epi32(_mm_add_epi32(lo, r64), 7), _mm_srai_epi32(_mm_add_epi32(hi, r64), 7));
                } else {
                    v = _mm_srai_epi16(_mm_add_epi16(_mm_loadu_si128((const __m128i *)(p + i)), r32), 6);
                }
                _mm_storel_epi64((__m128i *)(dst + y * stride + x), _mm_packus_epi16(v, v));
            }
            for (; x < w; x++) {
                int i = y * w + x;
                dst[y * stride + x] = clip_pixel(bi ? (p0[i] + p1[i] + 64) >> 7 : (p[i] + 32) >> 6);
            }
        }
#else
        // SSE2: uni-prediction stays within 16 bits; bi-prediction sums in 32.
        int shift2 = shift1 + 1; // 15 - BitDepth
        __m128i zero = _mm_setzero_si128(), vmax = _mm_set1_epi16((short)max);
        __m128i r1 = _mm_set1_epi16((short)(1 << (shift1 - 1))), r2 = _mm_set1_epi32(1 << (shift2 - 1));
        __m128i s1 = _mm_cvtsi32_si128(shift1), s2 = _mm_cvtsi32_si128(shift2);
        for (int y = 0; y < h; y++) {
            int x = 0;
            for (; x + 8 <= w; x += 8) {
                int i = y * w + x;
                __m128i v;
                if (bi) {
                    __m128i a = _mm_loadu_si128((const __m128i *)(p0 + i)), b = _mm_loadu_si128((const __m128i *)(p1 + i));
                    __m128i lo = _mm_add_epi32(_mm_srai_epi32(_mm_unpacklo_epi16(a, a), 16), _mm_srai_epi32(_mm_unpacklo_epi16(b, b), 16));
                    __m128i hi = _mm_add_epi32(_mm_srai_epi32(_mm_unpackhi_epi16(a, a), 16), _mm_srai_epi32(_mm_unpackhi_epi16(b, b), 16));
                    v = _mm_packs_epi32(_mm_sra_epi32(_mm_add_epi32(lo, r2), s2), _mm_sra_epi32(_mm_add_epi32(hi, r2), s2));
                } else {
                    v = _mm_sra_epi16(_mm_add_epi16(_mm_loadu_si128((const __m128i *)(p + i)), r1), s1);
                }
                _mm_storeu_si128((__m128i *)(dst + y * stride + x), _mm_min_epi16(_mm_max_epi16(v, zero), vmax));
            }
            for (; x < w; x++) {
                int i = y * w + x;
                dst[y * stride + x] = CLIP(bi ? (p0[i] + p1[i] + (1 << (shift2 - 1))) >> shift2
                                              : (p[i] + (1 << (shift1 - 1))) >> shift1);
            }
        }
#endif
        return;
    }
    // Explicit weights (8.5.3.3.4.3); offsets are in 8-bit units unless high_precision_offsets_enabled_flag.
    const HevcPredWeights *pw = &sh->pw;
    int log2wd = (c_idx ? pw->chroma_log2_denom : pw->luma_log2_denom) + shift1;
    int w0, w1, o0, o1, oscale = d->sps->high_precision_offsets ? 1 : 1 << (bits - 8);
#define WEIGHT(list) (c_idx ? pw->chroma_weight[list][mv->ref_idx[list]][c_idx - 1] : pw->luma_weight[list][mv->ref_idx[list]])
#define OFFSET(list) ((c_idx ? pw->chroma_offset[list][mv->ref_idx[list]][c_idx - 1] : pw->luma_offset[list][mv->ref_idx[list]]) * oscale)
    if (bi) {
        w0 = WEIGHT(0);
        w1 = WEIGHT(1);
        o0 = OFFSET(0);
        o1 = OFFSET(1);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int i = y * w + x;
                dst[y * stride + x] = CLIP((p0[i] * w0 + p1[i] * w1 + ((o0 + o1 + 1) << log2wd)) >> (log2wd + 1));
            }
    } else {
        w0 = WEIGHT(l);
        o0 = OFFSET(l);
        const int16_t *p = l ? p1 : p0;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int v = p[y * w + x] * w0;
                v = log2wd >= 1 ? ((v + (1 << (log2wd - 1))) >> log2wd) + o0 : v + o0;
                dst[y * stride + x] = CLIP(v);
            }
    }
#undef WEIGHT
#undef OFFSET
}

// Prediction of every component of a prediction block from its references.
static void FN(predict_inter)(HevcSw *d, int x_pb, int y_pb, int w, int h, const MvField *mv)
{
    const SliceInfo *si = d->si;
    for (int c = 0; c < (d->chroma ? 3 : 1); c++) {
        int sx = c ? d->sx : 0, sy = c ? d->sy : 0;
        int cx = x_pb >> sx, cy = y_pb >> sy, cw = w >> sx, ch = h >> sy;
        int bd = d->bd[c ? 1 : 0];
        for (int l = 0; l < 2; l++) {
            if (!(mv->pred & (1 << l)))
                continue;
            const HevcSwFrame *ref = si->ref[l][mv->ref_idx[l]];
            if (!ref) // only in a damaged stream
                continue;
            Mv m = mv->mv[l];
            int pw = ref->width >> sx, ph = ref->height >> sy;
            const pixel *plane = (const pixel *)ref->plane[c];
            if (c == 0) {
                FN(interpolate)(plane, ref->stride[0], pw, ph, cx + (m.x >> 2), cy + (m.y >> 2), cw, ch, m.x & 3,
                                m.y & 3, 8, luma_filter[m.x & 3], luma_filter[m.y & 3], d->inter[l], bd);
            } else { // (8-228): chroma vectors in 1/8 of a chroma sample, twice the luma ones where not subsampled
                int mx = m.x * (2 >> sx), my = m.y * (2 >> sy);
                FN(interpolate)(plane, ref->stride[c], pw, ph, cx + (mx >> 3), cy + (my >> 3), cw, ch, mx & 7,
                                my & 7, 4, chroma_filter[mx & 7], chroma_filter[my & 7], d->inter[l], bd);
            }
        }
        FN(store_prediction)(d, c, cx, cy, cw, ch, mv);
    }
}

#undef pixel
#undef DEPTH
#undef CLIP
#undef CAT_
#undef CAT
#undef FN
