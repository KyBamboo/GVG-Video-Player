// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// h264_sw_pred_tmpl.h - the sample code of h264_sw_pred.c, included once per
// sample size: BD 8 for 8-bit pictures (bytes), BD 16 for deeper ones
// (16-bit words, the bit depths read from the decoder at run time).

#if BD == 8
#define pixel uint8_t
#define DEPTH(c) 8
#define CLIP(v, max) clip_pixel(v)
#else
#define pixel uint16_t
#define DEPTH(c) (d->bd[(c) ? 1 : 0])
#define CLIP(v, max) clip_hbd(v, max)
#endif
#define CAT_(a, b) a##_##b
#define CAT(a, b) CAT_(a, b)
#define FN(x) CAT(x, BD)

static inline void FN(fill)(pixel *p, int v, int n)
{
    for (int i = 0; i < n; i++)
        p[i] = (pixel)v;
}

// The current component's sample (luma, or 4:4:4 Cb or Cr) at (x, y) relative to the current macroblock
static pixel *FN(luma_at)(const H264Sw *d, int x, int y)
{
    const PicView *f = &d->mbv;
    int c = d->comp;
    return (pixel *)f->plane[c] + (size_t)(d->mb_py * 16 + y) * f->stride[c] + d->mb_x * 16 + x;
}

// Intra_4x4 and Intra_8x8 share the angular modes; n is the block size and
// top[-1..2n-1], left[0..n-1] the (filtered) reference samples.
static void FN(angular)(pixel *dst, int stride, int n, int mode, const int *top, const int *left)
{
#define P(xx, yy) ((yy) < 0 ? top[(xx)] : left[(yy)]) // p[x,-1] or p[-1,y]; P(-1,-1) = top[-1]
    for (int y = 0; y < n; y++) {
        for (int x = 0; x < n; x++) {
            int v = 0;
            switch (mode) {
            case 3: // Diagonal_Down_Left
                v = (x == n - 1 && y == n - 1) ? (top[2 * n - 2] + 3 * top[2 * n - 1] + 2) >> 2
                                               : (top[x + y] + 2 * top[x + y + 1] + top[x + y + 2] + 2) >> 2;
                break;
            case 4: // Diagonal_Down_Right
                if (x > y)
                    v = (top[x - y - 2] + 2 * top[x - y - 1] + top[x - y] + 2) >> 2;
                else if (x < y)
                    v = (P(-1, y - x - 2) + 2 * P(-1, y - x - 1) + left[y - x] + 2) >> 2;
                else
                    v = (top[0] + 2 * top[-1] + left[0] + 2) >> 2;
                break;
            case 5: { // Vertical_Right
                int z = 2 * x - y;
                if (z >= 0 && !(z & 1))
                    v = (top[x - (y >> 1) - 1] + top[x - (y >> 1)] + 1) >> 1;
                else if (z > 0)
                    v = (top[x - (y >> 1) - 2] + 2 * top[x - (y >> 1) - 1] + top[x - (y >> 1)] + 2) >> 2;
                else if (z == -1)
                    v = (left[0] + 2 * top[-1] + top[0] + 2) >> 2;
                else
                    v = (left[y - 2 * x - 1] + 2 * P(-1, y - 2 * x - 2) + P(-1, y - 2 * x - 3) + 2) >> 2;
                break;
            }
            case 6: { // Horizontal_Down
                int z = 2 * y - x;
                if (z >= 0 && !(z & 1))
                    v = (P(-1, y - (x >> 1) - 1) + left[y - (x >> 1)] + 1) >> 1;
                else if (z > 0)
                    v = (P(-1, y - (x >> 1) - 2) + 2 * P(-1, y - (x >> 1) - 1) + left[y - (x >> 1)] + 2) >> 2;
                else if (z == -1)
                    v = (left[0] + 2 * top[-1] + top[0] + 2) >> 2;
                else
                    v = (top[x - 2 * y - 1] + 2 * top[x - 2 * y - 2] + top[x - 2 * y - 3] + 2) >> 2;
                break;
            }
            case 7: // Vertical_Left
                if (!(y & 1))
                    v = (top[x + (y >> 1)] + top[x + (y >> 1) + 1] + 1) >> 1;
                else
                    v = (top[x + (y >> 1)] + 2 * top[x + (y >> 1) + 1] + top[x + (y >> 1) + 2] + 2) >> 2;
                break;
            case 8: { // Horizontal_Up
                int z = x + 2 * y;
                if (z > 2 * n - 3)
                    v = left[n - 1];
                else if (z == 2 * n - 3)
                    v = (left[n - 2] + 3 * left[n - 1] + 2) >> 2;
                else if (!(z & 1))
                    v = (left[y + (x >> 1)] + left[y + (x >> 1) + 1] + 1) >> 1;
                else
                    v = (left[y + (x >> 1)] + 2 * left[y + (x >> 1) + 1] + left[y + (x >> 1) + 2] + 2) >> 2;
                break;
            }
            }
            dst[y * stride + x] = (pixel)v;
        }
    }
#undef P
}

static void FN(intra_4x4)(H264Sw *d, int blk, int mode, pixel *dst, int stride)
{
    int bx = blk_x(blk) * 4, by = blk_y(blk) * 4, mid = 1 << (DEPTH(d->comp) - 1);
    bool top = intra_avail(d, bx, by - 1, blk);
    bool left = bx ? intra_avail(d, bx - 1, by, blk) : left_avail(d, by, 4, blk, false);
    bool tl = intra_avail(d, bx - 1, by - 1, blk), tr = intra_avail(d, bx + 4, by - 1, blk);
    int t[9], *tp = t + 1, l[4];
    for (int i = 0; i < 9; i++)
        t[i] = mid;
    for (int i = 0; i < 4; i++)
        l[i] = mid;
    const pixel *above = dst - stride;
    if (top) {
        for (int x = 0; x < 4; x++)
            tp[x] = above[x];
        for (int x = 4; x < 8; x++)
            tp[x] = tr ? above[x] : above[3];
    }
    if (left)
        for (int y = 0; y < 4; y++)
            l[y] = dst[y * stride - 1];
    if (tl)
        tp[-1] = above[-1];
    switch (mode) {
    case 0:
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 4; x++)
                dst[y * stride + x] = (pixel)tp[x];
        return;
    case 1:
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 4; x++)
                dst[y * stride + x] = (pixel)l[y];
        return;
    case 2: {
        int v = mid;
        if (top && left)
            v = (tp[0] + tp[1] + tp[2] + tp[3] + l[0] + l[1] + l[2] + l[3] + 4) >> 3;
        else if (left)
            v = (l[0] + l[1] + l[2] + l[3] + 2) >> 2;
        else if (top)
            v = (tp[0] + tp[1] + tp[2] + tp[3] + 2) >> 2;
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 4; x++)
                dst[y * stride + x] = (pixel)v;
        return;
    }
    default:
        FN(angular)(dst, stride, 4, mode, tp, l);
    }
}

static void FN(intra_8x8)(H264Sw *d, int b8, int mode, pixel *dst, int stride)
{
    int bx = (b8 & 1) * 8, by = (b8 >> 1) * 8, cur = b8 * 4, mid = 1 << (DEPTH(d->comp) - 1);
    bool top = intra_avail(d, bx, by - 1, cur);
    bool left = bx ? intra_avail(d, bx - 1, by, cur) : left_avail(d, by, 8, cur, false);
    bool tl = intra_avail(d, bx - 1, by - 1, cur), tr = intra_avail(d, bx + 8, by - 1, cur);
    int p[17], *pt = p + 1, l[8]; // unfiltered: pt[-1..15], l[0..7]
    const pixel *above = dst - stride;
    if (top) {
        for (int x = 0; x < 8; x++)
            pt[x] = above[x];
        for (int x = 8; x < 16; x++)
            pt[x] = tr ? above[x] : above[7];
    }
    if (left)
        for (int y = 0; y < 8; y++)
            l[y] = dst[y * stride - 1];
    if (tl)
        pt[-1] = above[-1];

    // Reference sample filtering (8.3.2.2.1)
    int f[17], *ft = f + 1, fl[8];
    for (int i = 0; i < 17; i++)
        f[i] = mid;
    for (int i = 0; i < 8; i++)
        fl[i] = mid;
    if (top) {
        ft[0] = tl ? (pt[-1] + 2 * pt[0] + pt[1] + 2) >> 2 : (3 * pt[0] + pt[1] + 2) >> 2;
        for (int x = 1; x < 15; x++)
            ft[x] = (pt[x - 1] + 2 * pt[x] + pt[x + 1] + 2) >> 2;
        ft[15] = (pt[14] + 3 * pt[15] + 2) >> 2;
    }
    if (tl) {
        if (top && left)
            ft[-1] = (pt[0] + 2 * pt[-1] + l[0] + 2) >> 2;
        else if (top)
            ft[-1] = (3 * pt[-1] + pt[0] + 2) >> 2;
        else if (left)
            ft[-1] = (3 * pt[-1] + l[0] + 2) >> 2;
        else
            ft[-1] = pt[-1];
    }
    if (left) {
        fl[0] = tl ? (pt[-1] + 2 * l[0] + l[1] + 2) >> 2 : (3 * l[0] + l[1] + 2) >> 2;
        for (int y = 1; y < 7; y++)
            fl[y] = (l[y - 1] + 2 * l[y] + l[y + 1] + 2) >> 2;
        fl[7] = (l[6] + 3 * l[7] + 2) >> 2;
    }
    switch (mode) {
    case 0:
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++)
                dst[y * stride + x] = (pixel)ft[x];
        return;
    case 1:
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++)
                dst[y * stride + x] = (pixel)fl[y];
        return;
    case 2: {
        int v = mid, st = 0, sl = 0;
        for (int i = 0; i < 8; i++) {
            st += ft[i];
            sl += fl[i];
        }
        if (top && left)
            v = (st + sl + 8) >> 4;
        else if (left)
            v = (sl + 4) >> 3;
        else if (top)
            v = (st + 4) >> 3;
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++)
                dst[y * stride + x] = (pixel)v;
        return;
    }
    default:
        FN(angular)(dst, stride, 8, mode, ft, fl);
    }
}

static void FN(intra_16x16)(H264Sw *d, int mode)
{
    pixel *dst = FN(luma_at)(d, 0, 0);
    int stride = d->mbv.stride[d->comp], max = (1 << DEPTH(d->comp)) - 1;
    (void)max;
    bool top = intra_avail(d, 0, -1, 0), left = left_avail(d, 0, 16, 0, false), tl = intra_avail(d, -1, -1, 0);
    if ((mode == 0 && !top) || (mode == 1 && !left) || (mode == 3 && !(top && left && tl)))
        mode = 2; // a damaged stream: a mode whose samples aren't there (DC needs none; the others would read outside)
    const pixel *above = dst - stride;
    switch (mode) {
    case 0:
        for (int y = 0; y < 16; y++)
            memcpy(dst + y * stride, above, 16 * sizeof(pixel));
        return;
    case 1:
        for (int y = 0; y < 16; y++)
            FN(fill)(dst + y * stride, dst[y * stride - 1], 16);
        return;
    case 2: {
        int st = 0, sl = 0, v = 1 << (DEPTH(d->comp) - 1);
        for (int i = 0; i < 16; i++) {
            st += top ? above[i] : 0;
            sl += left ? dst[i * stride - 1] : 0;
        }
        if (top && left)
            v = (st + sl + 16) >> 5;
        else if (left)
            v = (sl + 8) >> 4;
        else if (top)
            v = (st + 8) >> 4;
        for (int y = 0; y < 16; y++)
            FN(fill)(dst + y * stride, v, 16);
        return;
    }
    default: { // Plane
        (void)tl;
        int hh = 0, vv = 0;
        for (int i = 0; i < 8; i++) {
            hh += (i + 1) * (above[8 + i] - above[6 - i]);
            vv += (i + 1) * (dst[(8 + i) * stride - 1] - dst[(6 - i) * stride - 1]);
        }
        int a = 16 * (dst[15 * stride - 1] + above[15]);
        int b = (5 * hh + 32) >> 6, c = (5 * vv + 32) >> 6;
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++)
                dst[y * stride + x] = (pixel)CLIP((a + b * (x - 7) + c * (y - 7) + 16) >> 5, max);
    }
    }
}

// Chroma (8.3.4), both components: 8 x 8, or 8 x 16 in 4:2:2.
static void FN(intra_chroma)(H264Sw *d, int mode)
{
    // DC prediction takes each 4x4 block's own left samples (8.3.4.1-3): in an MBAFF frame with constrained intra
    // prediction the two halves of the left column can lie in an intra and an inter macroblock
    int ch = d->mb_ch, half = ch >> 1;
    bool top = intra_avail(d, 0, -1, 0), left_half[2] = { left_avail(d, 0, half, 0, true), left_avail(d, half, half, 0, true) };
    bool left = left_half[0] && left_half[1];
    if ((mode == 1 && !left) || (mode == 2 && !top) || (mode == 3 && !(top && left && intra_avail(d, -1, -1, 0))))
        mode = 0; // a damaged stream: a mode whose samples aren't there (DC needs none; the others would read outside)
    int mid = 1 << (DEPTH(1) - 1), max = (1 << DEPTH(1)) - 1;
    (void)max;
    for (int c = 1; c <= 2; c++) {
        const PicView *f = &d->mbv;
        int stride = f->stride[c];
        pixel *dst = (pixel *)f->plane[c] + (size_t)d->mb_py * ch * stride + d->mb_x * 8;
        const pixel *above = dst - stride;
        switch (mode) {
        case 0: // DC, per 4x4 block: the top left one and those inside from both sides, the rest of the top row from
                // above first, the rest of the left column from the left first
            for (int blk = 0; blk < 2 * (ch >> 2); blk++) {
                int xo = (blk & 1) * 4, yo = (blk >> 1) * 4, st = 0, sl = 0, v = mid;
                bool left = left_half[yo >= half];
                for (int i = 0; i < 4; i++) {
                    st += top ? above[xo + i] : 0;
                    sl += left ? dst[(yo + i) * stride - 1] : 0;
                }
                if ((!xo && !yo) || (xo && yo)) {
                    if (top && left)
                        v = (st + sl + 4) >> 3;
                    else if (left)
                        v = (sl + 2) >> 2;
                    else if (top)
                        v = (st + 2) >> 2;
                } else if (xo) {
                    if (top)
                        v = (st + 2) >> 2;
                    else if (left)
                        v = (sl + 2) >> 2;
                } else {
                    if (left)
                        v = (sl + 2) >> 2;
                    else if (top)
                        v = (st + 2) >> 2;
                }
                for (int y = 0; y < 4; y++)
                    FN(fill)(dst + (yo + y) * stride + xo, v, 4);
            }
            break;
        case 1: // Horizontal
            for (int y = 0; y < ch; y++)
                FN(fill)(dst + y * stride, dst[y * stride - 1], 8);
            break;
        case 2: // Vertical
            for (int y = 0; y < ch; y++)
                memcpy(dst + y * stride, above, 8 * sizeof(pixel));
            break;
        default: { // Plane (8.3.4.4): yCF = 4 in 4:2:2, where c = (5 V + 32) >> 6
            int ycf = ch == 16 ? 4 : 0, hh = 0, vv = 0;
            for (int i = 0; i < 4; i++)
                hh += (i + 1) * (above[4 + i] - above[2 - i]);
            for (int i = 0; i < 4 + ycf; i++)
                vv += (i + 1) * (dst[(4 + ycf + i) * stride - 1] - dst[(2 + ycf - i) * stride - 1]);
            int a = 16 * (dst[(ch - 1) * stride - 1] + above[7]);
            int b = (34 * hh + 32) >> 6, cc = ((ycf ? 5 : 34) * vv + 32) >> 6;
            for (int y = 0; y < ch; y++)
                for (int x = 0; x < 8; x++)
                    dst[y * stride + x] = (pixel)CLIP((a + b * (x - 3) + cc * (y - 3 - ycf) + 16) >> 5, max);
        }
        }
    }
}

// ---------------------------------------------------------------------------
// Motion-compensated prediction (8.4.2); 8-bit pictures have SSE2 versions of
// the interpolation in h264_sw_pred.c.

#if BD == 16
static inline int tap6(int a, int b, int c, int d, int e, int f)
{
    return a - 5 * (b + e) + 20 * (c + d) + f;
}

// Luma sample interpolation (8.4.2.2.1) of component c (luma, or 4:4:4's Cb or Cr, which are interpolated as luma
// is); out has a stride of 16.
static void FN(luma_mc)(const H264Sw *d, const PicView *f, int c, int x, int y, int w, int h, Mv mv, pixel *out)
{
    int xi = x + (mv.x >> 2), yi = y + (mv.y >> 2), fx = mv.x & 3, fy = mv.y & 3;
    int W = f->width, H = f->height, max = (1 << d->bd[c ? 1 : 0]) - 1;
    const pixel *src;
    int ss;
    pixel edge[21 * 32]; // for blocks near the picture edge: samples with clamped coordinates
    const pixel *plane = (const pixel *)f->plane[c];
    if (xi >= 2 && yi >= 2 && xi + w + 3 <= W && yi + h + 3 <= H) {
        ss = f->stride[c];
        src = plane + (size_t)(yi - 2) * ss + xi - 2;
    } else {
        for (int r = 0; r < h + 5; r++) {
            const pixel *row = plane + (size_t)RT_CLAMP(yi - 2 + r, 0, H - 1) * f->stride[c];
            for (int c = 0; c < 32; c++)
                edge[r * 32 + c] = row[RT_CLAMP(xi - 2 + c, 0, W - 1)];
        }
        src = edge;
        ss = 32;
    }
    // src[r * ss + c] is the sample at (xi - 2 + c, yi - 2 + r): G(i, j) = src[(i + 2) * ss + j + 2]
#define G(i, j) src[((i) + 2) * ss + (j) + 2]
#define HSUM(i, j) tap6(G(i, (j) - 2), G(i, (j) - 1), G(i, j), G(i, (j) + 1), G(i, (j) + 2), G(i, (j) + 3))
#define VSUM(i, j) tap6(G((i) - 2, j), G((i) - 1, j), G(i, j), G((i) + 1, j), G((i) + 2, j), G((i) + 3, j))
#define HALF(s) CLIP(((s) + 16) >> 5, max)
#define AVG(a, b) (((a) + (b) + 1) >> 1)
    for (int i = 0; i < h; i++)
        for (int j = 0; j < w; j++) {
            int v;
            if (!fx && !fy) {
                v = G(i, j);
            } else {
                int jj = 0;
                if ((fx == 2 && fy) || (fy == 2 && fx)) // j, from the horizontal sums of six rows
                    jj = CLIP((tap6(HSUM(i - 2, j), HSUM(i - 1, j), HSUM(i, j), HSUM(i + 1, j), HSUM(i + 2, j), HSUM(i + 3, j))
                               + 512) >> 10, max);
                switch (fy * 4 + fx) {
                case 1: v = AVG(G(i, j), HALF(HSUM(i, j))); break;                     // a
                case 2: v = HALF(HSUM(i, j)); break;                                    // b
                case 3: v = AVG(G(i, j + 1), HALF(HSUM(i, j))); break;                 // c
                case 4: v = AVG(G(i, j), HALF(VSUM(i, j))); break;                     // d
                case 8: v = HALF(VSUM(i, j)); break;                                    // h
                case 12: v = AVG(G(i + 1, j), HALF(VSUM(i, j))); break;                // n
                case 5: v = AVG(HALF(HSUM(i, j)), HALF(VSUM(i, j))); break;            // e
                case 7: v = AVG(HALF(HSUM(i, j)), HALF(VSUM(i, j + 1))); break;        // g
                case 13: v = AVG(HALF(VSUM(i, j)), HALF(HSUM(i + 1, j))); break;       // p
                case 15: v = AVG(HALF(VSUM(i, j + 1)), HALF(HSUM(i + 1, j))); break;   // r
                case 6: v = AVG(HALF(HSUM(i, j)), jj); break;                           // f
                case 14: v = AVG(jj, HALF(HSUM(i + 1, j))); break;                      // q
                case 9: v = AVG(HALF(VSUM(i, j)), jj); break;                           // i
                case 11: v = AVG(jj, HALF(VSUM(i, j + 1))); break;                      // k
                default: v = jj; break;                                                 // j
                }
            }
            out[i * 16 + j] = (pixel)v;
        }
#undef G
#undef HSUM
#undef VSUM
#undef HALF
#undef AVG
}

// Chroma sample interpolation (8.4.2.2.2), eighth-sample vectors; stride 16.
static void FN(chroma_mc)(const H264Sw *d, const PicView *f, int c, int x, int y, int w, int h, Mv mv, pixel *out)
{
    int xi = x + (mv.x >> 3), yi = y + (mv.y >> 3), fx = mv.x & 7, fy = mv.y & 7;
    int W = f->width >> d->csx, H = f->height >> d->csy;
    const pixel *src, *plane = (const pixel *)f->plane[c];
    int ss;
    pixel edge[17 * 16]; // (4:2:2 blocks are up to 16 lines)
    if (xi >= 0 && yi >= 0 && xi + w + 1 <= W && yi + h + 1 <= H) {
        ss = f->stride[c];
        src = plane + (size_t)yi * ss + xi;
    } else {
        for (int r = 0; r < h + 1; r++) {
            const pixel *row = plane + (size_t)RT_CLAMP(yi + r, 0, H - 1) * f->stride[c];
            for (int k = 0; k < 16; k++)
                edge[r * 16 + k] = row[RT_CLAMP(xi + k, 0, W - 1)];
        }
        src = edge;
        ss = 16;
    }
    int wa = (8 - fx) * (8 - fy), wb = fx * (8 - fy), wc = (8 - fx) * fy, wd = fx * fy;
    for (int i = 0; i < h; i++)
        for (int j = 0; j < w; j++) {
            const pixel *p = src + i * ss + j;
            out[i * 16 + j] = (pixel)((wa * p[0] + wb * p[1] + wc * p[ss] + wd * p[ss + 1] + 32) >> 6);
        }
}
#endif

// Weighted sample prediction (8.4.2.3) into the picture.
static void FN(weight_block)(H264Sw *d, int comp, pixel *dst, int stride, int w, int h, const pixel *p0,
                             const pixel *p1, int r0, int r1)
{
    const H264SliceHeader *sh = d->sh;
    int mode = 0; // 0 default, 1 explicit, 2 implicit
    if (sh->slice_type == H264_SLICE_P || sh->slice_type == H264_SLICE_SP)
        mode = d->pps->weighted_pred ? 1 : 0;
    else if (sh->slice_type == H264_SLICE_B)
        mode = d->pps->weighted_bipred_idc;
    bool bi = p0 && p1;
    if (mode == 2 && !bi)
        mode = 0;
    if (mode == 0) { // default: copy, or (p0 + p1 + 1) >> 1
        const pixel *p = p0 ? p0 : p1;
        for (int i = 0; i < h; i++) {
            if (!bi) {
                memcpy(dst + i * stride, p + i * 16, (size_t)w * sizeof(pixel));
#if BD == 8
            } else if (w >= 8) { // _mm_avg_epu8 is exactly (a + b + 1) >> 1
                for (int j = 0; j < w; j += 8)
                    _mm_storel_epi64((__m128i *)(dst + i * stride + j),
                                     _mm_avg_epu8(load8(p0 + i * 16 + j), load8(p1 + i * 16 + j)));
#endif
            } else {
                for (int j = 0; j < w; j++)
                    dst[i * stride + j] = (pixel)((p0[i * 16 + j] + p1[i * 16 + j] + 1) >> 1);
            }
        }
        return;
    }
    int log_wd, w0 = 0, w1 = 0, o0 = 0, o1 = 0, depth = DEPTH(comp), max = (1 << depth) - 1;
    (void)max;
    bool fmb = d->mbaff && d->mb_field;
    if (mode == 2) {
        log_wd = 5;
        w1 = fmb ? d->si->implicit_fw1[d->mb_parity == H264_SW_BOTTOM][r0][r1] : d->si->implicit_w1[r0][r1];
        w0 = 64 - w1;
    } else {
        if (fmb) { // refIdxWP: the frame list's entry
            r0 >>= 1;
            r1 >>= 1;
        }
        log_wd = comp ? sh->chroma_log2_wd : sh->luma_log2_wd;
        if (p0) {
            w0 = comp ? sh->chroma_weight[0][r0][comp - 1] : sh->luma_weight[0][r0];
            o0 = comp ? sh->chroma_offset[0][r0][comp - 1] : sh->luma_offset[0][r0];
        }
        if (p1) {
            w1 = comp ? sh->chroma_weight[1][r1][comp - 1] : sh->luma_weight[1][r1];
            o1 = comp ? sh->chroma_offset[1][r1][comp - 1] : sh->luma_offset[1][r1];
        }
        o0 *= 1 << (depth - 8); // the offsets are in 8-bit units
        o1 *= 1 << (depth - 8);
    }
    for (int i = 0; i < h; i++) {
        for (int j = 0; j < w; j++) {
            int v;
            if (bi) {
                v = ((p0[i * 16 + j] * w0 + p1[i * 16 + j] * w1 + (1 << log_wd)) >> (log_wd + 1)) + ((o0 + o1 + 1) >> 1);
            } else {
                int p = (p0 ? p0 : p1)[i * 16 + j], ww = p0 ? w0 : w1, o = p0 ? o0 : o1;
                v = log_wd >= 1 ? ((p * ww + (1 << (log_wd - 1))) >> log_wd) + o : p * ww + o;
            }
            dst[i * stride + j] = (pixel)CLIP(v, max);
        }
    }
}

// Predict the block of w4 x h4 4x4 blocks at 4x4 position (x4, y4) of the picture.
static void FN(predict_rect)(H264Sw *d, int x4, int y4, int w4, int h4)
{
    int i = idx4(d, x4, y4);
    int r[2] = { d->ref_idx[0][i], d->ref_idx[1][i] };
    Mv mv[2] = { d->mv[0][i], d->mv[1][i] };
    pixel pred[2][3][256];
    bool have[2] = { false, false };
    int x = x4 * 4, y = d->mb_py * 16 + (y4 - d->mb_y * 4) * 4, w = w4 * 4, h = h4 * 4;
    for (int l = 0; l < 2; l++) {
        if (r[l] < 0)
            continue;
        int rs;
        uint32_t key;
        const H264SwFrame *rf = h264_ref_pic(d, l, r[l], &rs, &key);
        PicView v = plane_view(rf, rs, d->plane_id);
        int need = RT_CLAMP(y + h + 2 + (mv[l].y >> 2), 0, v.height - 1); // lowest luma row read
        swpool_wait_row(rs == H264_SW_FRAME ? &rf->progress : &rf->field_progress[rs == H264_SW_BOTTOM], need >> 4);
        FN(luma_mc)(d, &v, 0, x, y, w, h, mv[l], pred[l][0]);
        have[l] = true;
        if (d->cf == 3) { // 4:4:4: chroma interpolated as luma, with its vectors (8.4.2.2)
            FN(luma_mc)(d, &v, 1, x, y, w, h, mv[l], pred[l][1]);
            FN(luma_mc)(d, &v, 2, x, y, w, h, mv[l], pred[l][2]);
            continue;
        }
        if (!d->cf)
            continue;
        Mv cmv = mv[l];
        if (d->cf == 2) { // 4:2:2: vertically in quarter chroma samples (8.4.2.2.2), as eighths
            cmv.y = (int16_t)(cmv.y * 2);
        } else if (d->mb_field && rs != d->mb_parity) { // between fields of opposite parity: a quarter chroma field
            cmv.y = (int16_t)(cmv.y + (d->mb_parity == H264_SW_TOP ? -2 : 2)); // line up or down (Table 8-10)
        }
        FN(chroma_mc)(d, &v, 1, x >> 1, y >> d->csy, w >> 1, h >> d->csy, cmv, pred[l][1]);
        FN(chroma_mc)(d, &v, 2, x >> 1, y >> d->csy, w >> 1, h >> d->csy, cmv, pred[l][2]);
    }
    const PicView *f = &d->mbv;
    for (int c = 0; c < (d->cf ? 3 : 1); c++) {
        int sx = c ? d->csx : 0, sy = c ? d->csy : 0;
        pixel *dst = (pixel *)f->plane[c] + (size_t)(y >> sy) * f->stride[c] + (x >> sx);
        FN(weight_block)(d, c, dst, f->stride[c], w >> sx, h >> sy, have[0] ? pred[0][c] : NULL,
                         have[1] ? pred[1][c] : NULL, RT_MAX(r[0], 0), RT_MAX(r[1], 0));
    }
}

#undef pixel
#undef DEPTH
#undef CLIP
#undef FN
