#!/usr/bin/env python3
# SPDX-License-Identifier: MIT AND BSD-3-Clause
# Copyright (c) 2026 Kyle Tucker (LICENSE); the VP8 tables and transforms copied from RFC 6386, its licence (NOTICE).
"""
webp_enc.py - WebP test-stream generator (an encoder) for checking a WebP
decoder.

Written from RFC 9649 "WebP Image Format" (the RIFF container and the VP8L
lossless bitstream) and RFC 6386 (VP8, main text sections 1-19).  No codec
source code was used.  Python 3.11 standard library only.

Commands
  py -3.11 tests\\webp_enc.py suite OUTDIR [--seed N] [--no-verify]
      Writes a few hundred .webp files with sidecars and OUTDIR\\cases.json.
      Every lossless bitstream is decoded again by the small VP8L decoder in
      this file before it is written (unless --no-verify).
  py -3.11 tests\\webp_enc.py wincheck OUTDIR [--keep]
      Decodes every file of a suite with Windows' own WebP codec (WIC, through
      WPF's BitmapDecoder in Windows PowerShell), compares, and writes
      OUTDIR\\wincheck.json.
  py -3.11 tests\\webp_enc.py selftest
      Quick round trips of the internal encoders.

Sidecar formats (all integers little-endian u32)
  NAME.rgba      width, height, then width*height*4 bytes R,G,B,A (straight,
                 not premultiplied, alpha).  The exact expected output of a
                 lossless still image (VP8L, simple or inside VP8X).
  NAME.src.rgba  same layout: the picture a lossy file was encoded from
                 (compare by PSNR).  In files with an ALPH chunk the A channel
                 is exact (alpha is always lossless).
  NAME.yuv       width, height, then Y (width*height bytes), U and V
                 (((width+1)/2)*((height+1)/2) bytes each): the encoder's own
                 reconstruction of a lossy frame whose loop_filter_level is 0
                 (planes cropped to the picture size).  A VP8 decoder must
                 reproduce these planes exactly, before colour conversion.
  NAME.frames    canvas width, canvas height, frame count, then for every
                 displayed frame: duration in ms and width*height*4 RGBA bytes
                 of the composed canvas.  Composition per RFC 9649 2.7.2: the
                 canvas starts as transparent black (0,0,0,0) and "dispose to
                 background" also fills with transparent black (the ANIM
                 background colour is only a hint; it is recorded in
                 cases.json).
  NAME.fmask     canvas width, canvas height, frame count, then per frame
                 width*height bytes: 0 = pixel exact, 1 = alpha exact but RGB
                 comes from a lossy frame (approximate), 2 = approximate:
                 alpha-blended with a source alpha strictly between 0 and 255
                 (the file holds the RFC formula's value; integer
                 implementations round differently - Windows is up to 1 low).
                 Written only when some pixel is not exact.

cases.json lists every file with its kind (lossless, lossy, lossy_alpha,
animation), container, size, encoder options, the sidecars it has, per-file
encoder statistics and notes; "features" is the union over the suite.
"""

import argparse
import base64
import heapq
import json
import math
import os
import random
import struct
import subprocess
import sys
import tempfile
import time


# ===========================================================================
# small helpers

def u16(v):
    return struct.pack('<H', v)


def u24(v):
    return struct.pack('<I', v)[:3]


def u32(v):
    return struct.pack('<I', v)


def div_up(a, b):
    return (a + b - 1) // b


def clamp255(v):
    return 0 if v < 0 else (255 if v > 255 else v)


def st_inc(st, key, n=1):
    if st is not None:
        st[key] = st.get(key, 0) + n


def st_add(st, key, v):
    if st is not None:
        st.setdefault(key, set()).add(v)


def st_max(st, key, v):
    if st is not None and v > st.get(key, -1):
        st[key] = v


def add_px(a, b):
    """Per-channel (a + b) mod 256 of two ARGB words."""
    return ((((a & 0xff00ff00) + (b & 0xff00ff00)) & 0xff00ff00) |
            (((a & 0x00ff00ff) + (b & 0x00ff00ff)) & 0x00ff00ff))


def sub_px(a, b):
    """Per-channel (a - b) mod 256 of two ARGB words."""
    ag = 0x00ff00ff + (a & 0xff00ff00) - (b & 0xff00ff00)
    rb = 0xff00ff00 + (a & 0x00ff00ff) - (b & 0x00ff00ff)
    return (ag & 0xff00ff00) | (rb & 0x00ff00ff)


def argb_to_rgba(px):
    out = bytearray(len(px) * 4)
    j = 0
    for p in px:
        out[j] = (p >> 16) & 255
        out[j + 1] = (p >> 8) & 255
        out[j + 2] = p & 255
        out[j + 3] = p >> 24
        j += 4
    return bytes(out)


def rgba_file(w, h, px):
    return u32(w) + u32(h) + argb_to_rgba(px)


class VP8LError(Exception):
    pass


# ===========================================================================
# VP8L (RFC 9649 section 3)

# Distance-code to (xi, yi) offsets, RFC 9649 figure 20 (extracted from the
# RFC text).
DIST_MAP = (
    (0, 1), (1, 0), (1, 1), (-1, 1), (0, 2), (2, 0), (1, 2), (-1, 2), (2, 1),
    (-2, 1), (2, 2), (-2, 2), (0, 3), (3, 0), (1, 3), (-1, 3), (3, 1), (-3, 1),
    (2, 3), (-2, 3), (3, 2), (-3, 2), (0, 4), (4, 0), (1, 4), (-1, 4), (4, 1),
    (-4, 1), (3, 3), (-3, 3), (2, 4), (-2, 4), (4, 2), (-4, 2), (0, 5), (3, 4),
    (-3, 4), (4, 3), (-4, 3), (5, 0), (1, 5), (-1, 5), (5, 1), (-5, 1), (2, 5),
    (-2, 5), (5, 2), (-5, 2), (4, 4), (-4, 4), (3, 5), (-3, 5), (5, 3), (-5, 3),
    (0, 6), (6, 0), (1, 6), (-1, 6), (6, 1), (-6, 1), (2, 6), (-2, 6), (6, 2),
    (-6, 2), (4, 5), (-4, 5), (5, 4), (-5, 4), (3, 6), (-3, 6), (6, 3), (-6, 3),
    (0, 7), (7, 0), (1, 7), (-1, 7), (5, 5), (-5, 5), (7, 1), (-7, 1), (4, 6),
    (-4, 6), (6, 4), (-6, 4), (2, 7), (-2, 7), (7, 2), (-7, 2), (3, 7), (-3, 7),
    (7, 3), (-7, 3), (5, 6), (-5, 6), (6, 5), (-6, 5), (8, 0), (4, 7), (-4, 7),
    (7, 4), (-7, 4), (8, 1), (8, 2), (6, 6), (-6, 6), (8, 3), (5, 7), (-5, 7),
    (7, 5), (-7, 5), (8, 4), (6, 7), (-6, 7), (7, 6), (-7, 6), (8, 5), (7, 7),
    (-7, 7), (8, 6), (8, 7))
assert len(DIST_MAP) == 120

CL_ORDER = (17, 18, 0, 1, 2, 3, 4, 5, 16, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15)

TR_PREDICTOR, TR_COLOR, TR_SUBGREEN, TR_INDEX = 0, 1, 2, 3
TR_NAMES = {'predictor': TR_PREDICTOR, 'color': TR_COLOR,
            'subtract_green': TR_SUBGREEN, 'color_indexing': TR_INDEX}


class BitWriter:
    """LSB-first bit packer (RFC 9649 3.2)."""
    __slots__ = ('acc', 'n', 'out')

    def __init__(self):
        self.acc = 0
        self.n = 0
        self.out = bytearray()

    def put(self, v, nb):
        if nb == 0:
            return
        if v < 0 or v >> nb:
            raise ValueError('value %d does not fit in %d bits' % (v, nb))
        self.acc |= v << self.n
        self.n += nb
        while self.n >= 8:
            self.out.append(self.acc & 255)
            self.acc >>= 8
            self.n -= 8

    def getvalue(self):
        out = bytearray(self.out)
        if self.n:
            out.append(self.acc & 255)
        return bytes(out)


def rev_bits(c, n):
    r = 0
    for _ in range(n):
        r = (r << 1) | (c & 1)
        c >>= 1
    return r


def huffman_lengths(freqs, limit):
    """Code lengths of a Huffman code for freqs, no longer than limit."""
    n = len(freqs)
    lengths = [0] * n
    syms = [s for s in range(n) if freqs[s] > 0]
    if not syms:
        return lengths
    if len(syms) == 1:
        lengths[syms[0]] = 1
        return lengths
    f0 = [freqs[s] for s in syms]
    f = f0
    bias = 1
    m = len(syms)
    while True:
        heap = [(f[k], k, k) for k in range(m)]
        heapq.heapify(heap)
        parent = [-1] * (2 * m)
        nxt = m
        tie = m
        while len(heap) > 1:
            w1, _, a = heapq.heappop(heap)
            w2, _, b = heapq.heappop(heap)
            parent[a] = nxt
            parent[b] = nxt
            heapq.heappush(heap, (w1 + w2, tie, nxt))
            tie += 1
            nxt += 1
        depth = []
        for k in range(m):
            d = 0
            x = k
            while parent[x] >= 0:
                x = parent[x]
                d += 1
            depth.append(d)
        if max(depth) <= limit:
            for k, s in enumerate(syms):
                lengths[s] = depth[k]
            return lengths
        # too deep: flatten the rare end a little and retry
        f = [x + bias for x in f0]
        bias += 1 + bias // 4


def canonical_codes(lengths):
    """Canonical (DEFLATE-style) code values for the given lengths."""
    maxlen = max(lengths) if lengths else 0
    count = [0] * (maxlen + 1)
    for l in lengths:
        if l:
            count[l] += 1
    nxt = [0] * (maxlen + 2)
    code = 0
    for bits in range(1, maxlen + 1):
        code = (code + count[bits - 1]) << 1
        nxt[bits] = code
    codes = [0] * len(lengths)
    for s, l in enumerate(lengths):
        if l:
            codes[s] = nxt[l]
            nxt[l] += 1
    return codes


class PCode:
    """An encoding table: nbits[s] bits of the (bit-reversed) code cd[s]."""
    __slots__ = ('nb', 'cd', 'ok')

    def __init__(self, nb, cd, ok):
        self.nb = nb
        self.cd = cd
        self.ok = ok

    def put(self, bw, s):
        if not self.ok[s]:
            raise ValueError('symbol %d not in prefix code' % s)
        nb = self.nb[s]
        if nb:
            bw.put(self.cd[s], nb)


def rle_code_lengths(lengths, mode):
    """Code-length tokens (symbol, extra value, extra bits) for lengths.

    mode 'none': literal lengths only; 'basic': 17/18 for zero runs and 16
    after a literal; 'full': like basic, but 16 is also used whenever the
    previous non-zero length (initially 8) repeats, even right after zeros or
    at the very start."""
    out = []
    n = len(lengths)
    i = 0
    prev = 8
    while i < n:
        v = lengths[i]
        j = i
        while j < n and lengths[j] == v:
            j += 1
        run = j - i
        if mode == 'none':
            out.extend((v, 0, 0) for _ in range(run))
        elif v == 0:
            r = run
            while r >= 11:
                c = min(r, 138)
                out.append((18, c - 11, 7))
                r -= c
            if r >= 3:
                out.append((17, r - 3, 3))
                r = 0
            out.extend((0, 0, 0) for _ in range(r))
        else:
            r = run
            if not (mode == 'full' and v == prev and r >= 3):
                out.append((v, 0, 0))
                r -= 1
            prev = v
            while r >= 3:
                c = min(r, 6)
                out.append((16, c - 3, 2))
                r -= c
            out.extend((v, 0, 0) for _ in range(r))
        i = j
    return out


def write_code_lengths(bw, lengths, po, st):
    """Normal code length code (RFC 9649 3.7.2.1.2)."""
    toks = rle_code_lengths(lengths, po.get('rle', 'basic'))
    use_max = po.get('max_symbol', False)
    if use_max:
        last = max(k for k, t in enumerate(toks) if (0 < t[0] < 16) or t[0] == 16)
        trimmed = toks[:last + 1]
        if len(trimmed) >= 2:
            toks = trimmed
        else:
            use_max = False
    h = [0] * 19
    for t in toks:
        h[t[0]] += 1
    cl = huffman_lengths(h, 7)
    nz = [s for s in range(19) if cl[s]]
    single = False
    if len(nz) == 1:
        if po.get('cl_single'):
            single = True
            st_inc(st, 'cl_single_leaf')
        else:
            dummy = 17 if nz[0] != 17 else 18
            cl[dummy] = 1
    ncl = 4
    for k in range(19):
        if cl[CL_ORDER[k]]:
            ncl = max(ncl, k + 1)
    bw.put(ncl - 4, 4)
    for k in range(ncl):
        bw.put(cl[CL_ORDER[k]], 3)
    if use_max:
        ms = len(toks) - 2
        k = po.get('max_symbol_k')
        if k is None:
            k = 0
            while ms >= 1 << (2 + 2 * k):
                k += 1
        if ms >= 1 << (2 + 2 * k):
            raise ValueError('max_symbol_k too small')
        bw.put(1, 1)
        bw.put(k, 3)
        bw.put(ms, 2 + 2 * k)
        st_inc(st, 'max_symbol')
    else:
        bw.put(0, 1)
    codes = canonical_codes(cl)
    for sym, ev, eb in toks:
        if not single:
            bw.put(rev_bits(codes[sym], cl[sym]), cl[sym])
        if eb:
            bw.put(ev, eb)
        if sym >= 16:
            st_inc(st, 'cl_rep%d' % sym)
    if po.get('rle') == 'full':
        st_inc(st, 'rle_full')


def write_prefix_code(bw, hist, size, po, st):
    """Writes one prefix code for histogram hist and returns its PCode."""
    used = [s for s in range(size) if hist[s]]
    if not used:
        used = [0]     # empty code: coded as the single symbol 0 (3.7.2.1.1)
    nb = [0] * size
    cd = [0] * size
    ok = [False] * size
    if len(used) <= 2 and used[-1] < 256 and po.get('simple', True):
        bw.put(1, 1)
        first8 = po.get('first8', False)
        if len(used) == 1:
            s = used[0]
            bw.put(0, 1)
            if s < 2 and not first8:
                bw.put(0, 1)
                bw.put(s, 1)
                st_inc(st, 'simple1_1bit')
            else:
                bw.put(1, 1)
                bw.put(s, 8)
                st_inc(st, 'simple1_8bit')
            ok[s] = True
        else:
            a, b = used
            first, second = (b, a) if po.get('swap2') else (a, b)
            bw.put(1, 1)
            if first < 2 and not first8:
                bw.put(0, 1)
                bw.put(first, 1)
            else:
                bw.put(1, 1)
                bw.put(first, 8)
            bw.put(second, 8)
            nb[a] = nb[b] = 1
            cd[a] = 0
            cd[b] = 1
            ok[a] = ok[b] = True
            st_inc(st, 'simple2_swapped' if first > second else 'simple2')
        return PCode(nb, cd, ok)
    bw.put(0, 1)
    if len(used) == 1:
        # A single leaf in a normal code: its length is 1 but no bits are
        # consumed when it is used (3.7.2.1).
        lengths = [0] * size
        lengths[used[0]] = 1
        write_code_lengths(bw, lengths, po, st)
        ok[used[0]] = True
        st_inc(st, 'normal_single_leaf')
        return PCode(nb, cd, ok)
    lengths = huffman_lengths(hist, 15)
    write_code_lengths(bw, lengths, po, st)
    codes = canonical_codes(lengths)
    for s in range(size):
        if lengths[s]:
            nb[s] = lengths[s]
            cd[s] = rev_bits(codes[s], lengths[s])
            ok[s] = True
    st_inc(st, 'normal')
    st_max(st, 'max_code_length', max(lengths))
    return PCode(nb, cd, ok)


def prefix_encode(v):
    """LZ77 prefix coding (3.6.2.2) of v >= 1: (prefix code, extra bits, extra value)."""
    if v <= 4:
        return v - 1, 0, 0
    v -= 1
    hb = v.bit_length() - 1
    second = (v >> (hb - 1)) & 1
    eb = hb - 1
    return 2 * hb + second, eb, v & ((1 << eb) - 1)


# --------------------------------------------------------------- predictors

def avg2(a, b):
    return (((a ^ b) & 0xfefefefe) >> 1) + (a & b)


def _select(L, T, TL):
    pl = pt = 0
    for sh in (0, 8, 16, 24):
        l = (L >> sh) & 255
        t = (T >> sh) & 255
        tl = (TL >> sh) & 255
        pl += abs(t - tl)          # |estimate - L|
        pt += abs(l - tl)          # |estimate - T|
    return L if pl < pt else T


def _clamp_full(a, b, c):
    r = 0
    for sh in (0, 8, 16, 24):
        v = ((a >> sh) & 255) + ((b >> sh) & 255) - ((c >> sh) & 255)
        r |= (0 if v < 0 else 255 if v > 255 else v) << sh
    return r


def _clamp_half(a, b):
    r = 0
    for sh in (0, 8, 16, 24):
        x = (a >> sh) & 255
        d = x - ((b >> sh) & 255)
        v = x + (d // 2 if d >= 0 else -((-d) // 2))     # C division truncates
        r |= (0 if v < 0 else 255 if v > 255 else v) << sh
    return r


PREDICTORS = (
    lambda L, T, TR, TL: 0xff000000,
    lambda L, T, TR, TL: L,
    lambda L, T, TR, TL: T,
    lambda L, T, TR, TL: TR,
    lambda L, T, TR, TL: TL,
    lambda L, T, TR, TL: avg2(avg2(L, TR), T),
    lambda L, T, TR, TL: avg2(L, TL),
    lambda L, T, TR, TL: avg2(L, T),
    lambda L, T, TR, TL: avg2(TL, T),
    lambda L, T, TR, TL: avg2(T, TR),
    lambda L, T, TR, TL: avg2(avg2(L, TL), avg2(T, TR)),
    lambda L, T, TR, TL: _select(L, T, TL),
    lambda L, T, TR, TL: _clamp_full(L, T, TL),
    lambda L, T, TR, TL: _clamp_half(avg2(L, T), TL),
)


def _res_cost(r):
    c = 0
    for sh in (0, 8, 16, 24):
        v = (r >> sh) & 255
        c += v if v < 128 else 256 - v
    return c


def best_pred_modes(px, w, h, sb, tw, th, step):
    modes = []
    bs = 1 << sb
    for by in range(th):
        for bx in range(tw):
            best = None
            ys = range(max(1, by * bs), min(h, (by + 1) * bs), step)
            xs = range(max(1, bx * bs), min(w, (bx + 1) * bs), step)
            for m in range(14):
                f = PREDICTORS[m]
                c = 0
                for y in ys:
                    row = y * w
                    for x in xs:
                        i = row + x
                        c += _res_cost(sub_px(px[i], f(px[i - 1], px[i - w], px[i - w + 1], px[i - w - 1])))
                if best is None or c < best[0]:
                    best = (c, m)
            modes.append(best[1])
    return modes


def predictor_forward(px, w, h, sb, o, st):
    bs = 1 << sb
    tw = div_up(w, bs)
    th = div_up(h, bs)
    nblk = tw * th
    pol = o.get('pred_modes', 'best')
    if pol == 'cycle':
        off = o.get('pred_offset', 0)
        modes = [(k + off) % 14 for k in range(nblk)]
    elif pol == 'random':
        rng = random.Random(o.get('pred_seed', 11))
        modes = [rng.randrange(14) for _ in range(nblk)]
    elif isinstance(pol, int):
        modes = [pol] * nblk
    elif isinstance(pol, list):
        modes = [pol[k % len(pol)] for k in range(nblk)]
    else:
        step = 2 if w * h > 40000 else 1
        modes = best_pred_modes(px, w, h, sb, tw, th, step)
    out = [0] * (w * h)
    for y in range(h):
        row = y * w
        if y == 0:
            out[0] = sub_px(px[0], 0xff000000)
            for x in range(1, w):
                out[x] = sub_px(px[x], px[x - 1])
            continue
        out[row] = sub_px(px[row], px[row - w])
        mrow = (y >> sb) * tw
        for x in range(1, w):
            i = row + x
            f = PREDICTORS[modes[mrow + (x >> sb)]]
            out[i] = sub_px(px[i], f(px[i - 1], px[i - w], px[i - w + 1], px[i - w - 1]))
    junk = random.Random(23) if o.get('pred_junk') else None
    img = []
    for m in modes:
        if junk:
            img.append((junk.randrange(256) << 24) | (junk.randrange(256) << 16) | (m << 8) | junk.randrange(256))
        else:
            img.append(0xff000000 | (m << 8))
    if st is not None and w > 1 and h > 1:
        for by in range(th):
            for bx in range(tw):
                if (bx + 1) * bs > 1 and (by + 1) * bs > 1:
                    st_add(st, 'pred_modes', modes[by * tw + bx])
    return out, img, tw, th


def _s8(v):
    return v - 256 if v > 127 else v


def fit_cte(px, w, h, x0, y0, bs):
    sgg = sgr = sgb = srr = srb = 0
    for y in range(y0, min(h, y0 + bs)):
        for x in range(x0, min(w, x0 + bs)):
            p = px[y * w + x]
            r = _s8((p >> 16) & 255)
            g = _s8((p >> 8) & 255)
            b = _s8(p & 255)
            sgg += g * g
            sgr += g * r
            sgb += g * b
            srr += r * r
            srb += r * b
    g2r = int(round(32 * sgr / sgg)) if sgg else 0
    g2b = int(round(32 * sgb / sgg)) if sgg else 0
    r2b = int(round(32 * srb / srr)) if srr else 0
    c = lambda v: max(-128, min(127, v))
    return c(g2r), c(g2b), c(r2b)


def color_forward(px, w, h, sb, o, st):
    bs = 1 << sb
    tw = div_up(w, bs)
    th = div_up(h, bs)
    pol = o.get('color_mult', 'fit')
    rng = random.Random(o.get('color_seed', 3))
    ctes = []
    for by in range(th):
        for bx in range(tw):
            if pol == 'random':
                c = (rng.randint(-128, 127), rng.randint(-128, 127), rng.randint(-128, 127))
            elif isinstance(pol, list):
                c = tuple(pol[(by * tw + bx) % len(pol)]) if isinstance(pol[0], list) else tuple(pol)
            else:
                c = fit_cte(px, w, h, bx * bs, by * bs, bs)
            ctes.append(c)
            st_add(st, 'color_ctes', c)
    out = [0] * (w * h)
    for y in range(h):
        row = y * w
        crow = (y >> sb) * tw
        for x in range(w):
            g2r, g2b, r2b = ctes[crow + (x >> sb)]
            p = px[row + x]
            r = (p >> 16) & 255
            g = (p >> 8) & 255
            b = p & 255
            sg = _s8(g)
            sr = _s8(r)
            nr = (r - ((g2r * sg) >> 5)) & 255
            nb = (b - ((g2b * sg) >> 5) - ((r2b * sr) >> 5)) & 255
            out[row + x] = (p & 0xff00ff00) | (nr << 16) | nb
    img = [0xff000000 | ((r2b & 255) << 16) | ((g2b & 255) << 8) | (g2r & 255)
           for (g2r, g2b, r2b) in ctes]
    return out, img, tw, th


def index_bits(n):
    return 3 if n <= 2 else 2 if n <= 4 else 1 if n <= 16 else 0


def make_palette(px, o):
    seen = {}
    oor = o.get('palette_oor', False)
    for p in px:
        if p not in seen and not (oor and p == 0):
            seen[p] = len(seen)
    pal = list(seen)
    order = o.get('palette_order', 'first')
    if order == 'sorted':
        pal.sort()
    elif order == 'shuffle':
        random.Random(o.get('palette_seed', 5)).shuffle(pal)
    pad = o.get('palette_pad', 0)
    rng = random.Random(77)
    while pad > 0:
        c = rng.getrandbits(32)
        if c not in seen and c != 0:
            seen[c] = len(seen)
            pal.append(c)
            pad -= 1
    if not pal:
        pal = [0xff000000]
    if len(pal) > 256:
        raise ValueError('too many colours for colour indexing: %d' % len(pal))
    return pal


def color_index_forward(px, w, h, pal, o, st):
    n = len(pal)
    wb = index_bits(n)
    bits = 8 >> wb
    per = 1 << wb
    idx = {c: i for i, c in enumerate(pal)}
    if o.get('palette_oor'):
        if n >= (1 << bits):
            raise ValueError('no out-of-range index available')
        idx.setdefault(0, (1 << bits) - 1)
    pw = div_up(w, per)
    out = []
    for y in range(h):
        row = y * w
        for xp in range(pw):
            g = 0
            for k in range(per):
                x = xp * per + k
                if x >= w:
                    break
                g |= idx[px[row + x]] << (bits * k)
            out.append(0xff000000 | (g << 8))
    st_add(st, 'palette_sizes', n)
    st_add(st, 'index_width_bits', wb)
    return out, pw, wb


# --------------------------------------------------------------- LZ77, cache

def map_code_table(w):
    t = {}
    clamped = []
    for idx, (xi, yi) in enumerate(DIST_MAP):
        d = xi + yi * w
        if d < 1:
            clamped.append(idx + 1)
            d = 1
        if d not in t:
            t[d] = idx + 1
    return t, clamped


def lz77_tokens(px, w, cfg):
    """Tokens: (0, argb) literal, (2, length, distance_code) copy."""
    mode = cfg.get('lz77', 'hash')
    n = len(px)
    if mode == 'none' or n < 2:
        return [(0, p) for p in px]
    dist_mode = cfg.get('dist', 'map')
    min_len = cfg.get('min_match', 3)
    max_len = cfg.get('max_len', 4096)
    chain_len = cfg.get('chain', 8)
    mt, clamped = map_code_table(w)
    if dist_mode == 'plain':
        def code_of(d):
            return d + 120
    elif dist_mode == 'clamp' and clamped:
        def code_of(d):
            return clamped[0] if d == 1 else mt.get(d, d + 120)
    else:
        def code_of(d):
            return mt.get(d, d + 120)
    if mode == 'map':
        fixed = sorted(mt)
    else:
        fixed = [1] if w == 1 else [1, w]
    use_hash = mode in ('hash', 'map')
    chains = {}
    toks = []
    i = 0
    while i < n:
        lim = min(max_len, n - i)
        best_l = 0
        best_d = 0
        if lim >= min_len:
            p0 = px[i]
            cands = [d for d in fixed if d <= i]
            if use_hash and i + 2 < n:
                lst = chains.get((p0, px[i + 1], px[i + 2]))
                if lst:
                    cands.extend(i - j for j in reversed(lst[-chain_len:]))
            for d in cands:
                s = i - d
                if px[s] != p0:
                    continue
                l = 1
                while l < lim and px[s + l] == px[i + l]:
                    l += 1
                if l > best_l or (l == best_l and code_of(d) < code_of(best_d)):
                    best_l = l
                    best_d = d
                    if l == lim:
                        break
        if best_l >= min_len:
            toks.append((2, best_l, code_of(best_d)))
            if use_hash:
                for j in range(i, min(i + best_l, n - 2)):
                    chains.setdefault((px[j], px[j + 1], px[j + 2]), []).append(j)
            i += best_l
        else:
            toks.append((0, px[i]))
            if use_hash and i + 2 < n:
                chains.setdefault((px[i], px[i + 1], px[i + 2]), []).append(i)
            i += 1
    return toks


def cache_index(p, bits):
    return ((p * 0x1e35a7bd) & 0xffffffff) >> (32 - bits)


def apply_color_cache(toks, px, bits, st):
    size = 1 << bits
    cache = [0] * size
    shift = 32 - bits
    out = []
    pos = 0
    zero_seen = False
    for t in toks:
        if t[0] == 0:
            p = t[1]
            k = ((p * 0x1e35a7bd) & 0xffffffff) >> shift
            if cache[k] == p:
                out.append((1, k))
                st_inc(st, 'cache_hits')
                if p == 0 and not zero_seen:
                    st_inc(st, 'cache_initial_zero_hit')
            else:
                out.append(t)
                cache[k] = p
            if p == 0:
                zero_seen = True
            pos += 1
        else:
            out.append(t)
            for j in range(pos, pos + t[1]):
                p = px[j]
                cache[((p * 0x1e35a7bd) & 0xffffffff) >> shift] = p
                if p == 0:
                    zero_seen = True
            pos += t[1]
    return out


def assign_groups(px, w, h, pb, mw, mh, meta):
    kind = meta.get('groups', 'tiles')
    ng = meta.get('n', 4)
    g = []
    if kind == 'random':
        rng = random.Random(meta.get('seed', 5))
        g = [rng.randrange(ng) for _ in range(mw * mh)]
    elif kind == 'index':
        g = [k % ng for k in range(mw * mh)]
    elif kind == 'stripes':
        g = [by % ng for by in range(mh) for bx in range(mw)]
    elif kind == 'content':
        bs = 1 << pb
        for by in range(mh):
            for bx in range(mw):
                s = c = 0
                for y in range(by * bs, min(h, by * bs + bs)):
                    for x in range(bx * bs, min(w, bx * bs + bs)):
                        s += (px[y * w + x] >> 8) & 255
                        c += 1
                g.append(min(ng - 1, (s // c) * ng // 256))
    else:
        g = [(bx + 3 * by) % ng for by in range(mh) for bx in range(mw)]
    ids = meta.get('ids')
    if ids:
        g = [ids[x % len(ids)] for x in g]
    return g


SUB_DEFAULT = {'lz77': 'rle'}


def encode_image_data(bw, px, w, h, o, st, role):
    """Colour cache info, meta prefix codes (main image only), prefix codes
    and LZ77-coded data (RFC 9649 3.6-3.8)."""
    cfg = o if role == 'main' else o.get('sub', SUB_DEFAULT)
    toks = lz77_tokens(px, w, cfg)
    cb = cfg.get('cache_bits', 0)
    if cb:
        toks = apply_color_cache(toks, px, cb, st)
        bw.put(1, 1)
        bw.put(cb, 4)
        st_add(st, 'cache_bits', cb)
        if role != 'main':
            st_inc(st, 'sub_image_cache')
    else:
        bw.put(0, 1)
    csize = (1 << cb) if cb else 0
    ngroups = 1
    gid = None
    pb = mw = 0
    if role == 'main':
        meta = o.get('meta')
        if meta:
            pb = meta['bits']
            mw = div_up(w, 1 << pb)
            mh = div_up(h, 1 << pb)
            gid = assign_groups(px, w, h, pb, mw, mh, meta)
            ngroups = max(gid) + 1
            junk = random.Random(17) if meta.get('junk') else None
            ent = []
            for g in gid:
                v = ((g >> 8) << 16) | ((g & 255) << 8)
                if junk:
                    v |= (junk.randrange(256) << 24) | junk.randrange(256)
                ent.append(v)
            bw.put(1, 1)
            bw.put(pb - 2, 3)
            encode_image_data(bw, ent, mw, mh, o, st, 'sub')
            st_max(st, 'meta_groups', ngroups)
            st_add(st, 'meta_bits', pb)
            st_max(st, 'meta_unused_groups', ngroups - len(set(gid)))
        else:
            bw.put(0, 1)
    asz = 280 + csize
    hists = [[[0] * asz, [0] * 256, [0] * 256, [0] * 256, [0] * 40] for _ in range(ngroups)]
    tg = []
    pos = 0
    for t in toks:
        if gid is None:
            g = 0
        else:
            y, x = divmod(pos, w)
            g = gid[(y >> pb) * mw + (x >> pb)]
        tg.append(g)
        H = hists[g]
        if t[0] == 0:
            p = t[1]
            H[0][(p >> 8) & 255] += 1
            H[1][(p >> 16) & 255] += 1
            H[2][p & 255] += 1
            H[3][p >> 24] += 1
            pos += 1
        elif t[0] == 1:
            H[0][280 + t[1]] += 1
            pos += 1
        else:
            H[0][256 + prefix_encode(t[1])[0]] += 1
            H[4][prefix_encode(t[2])[0]] += 1
            pos += t[1]
    copts = cfg.get('codes', {})
    per_group = cfg.get('group_codes')
    codes = []
    for g in range(ngroups):
        po = per_group[g % len(per_group)] if per_group else copts
        codes.append([write_prefix_code(bw, hists[g][k], len(hists[g][k]), po, st) for k in range(5)])
    for t, g in zip(toks, tg):
        C = codes[g]
        if t[0] == 0:
            p = t[1]
            C[0].put(bw, (p >> 8) & 255)
            C[1].put(bw, (p >> 16) & 255)
            C[2].put(bw, p & 255)
            C[3].put(bw, p >> 24)
            st_inc(st, 'literals')
        elif t[0] == 1:
            C[0].put(bw, 280 + t[1])
        else:
            pc, eb, ev = prefix_encode(t[1])
            C[0].put(bw, 256 + pc)
            bw.put(ev, eb)
            st_max(st, 'max_length', t[1])
            st_add(st, 'length_prefixes', pc)
            pc, eb, ev = prefix_encode(t[2])
            C[4].put(bw, pc)
            bw.put(ev, eb)
            st_inc(st, 'copies')
            st_add(st, 'dist_prefixes', pc)
            if t[2] <= 120:
                st_add(st, 'map_codes', t[2])
            else:
                st_inc(st, 'plain_dist_copies')
                st_max(st, 'max_plain_distance', t[2] - 120)


def vp8l_encode(px, w, h, o, st=None, header=True):
    """VP8L bitstream for ARGB pixels px.  header=False gives the bare
    image-stream used by ALPH (compression 1)."""
    bw = BitWriter()
    if header:
        hint = o.get('alpha_hint')
        if hint is None:
            hint = 1 if any((p >> 24) != 255 for p in px) else 0
        bw.put(0x2f, 8)
        bw.put(w - 1, 14)
        bw.put(h - 1, 14)
        bw.put(hint, 1)
        bw.put(0, 3)
    cur = px
    cw = w
    order = []
    for t in o.get('transforms', ()):
        bw.put(1, 1)
        if t == 'predictor':
            sb = o.get('pred_bits', 4)
            cur, img, tw, th = predictor_forward(cur, cw, h, sb, o, st)
            bw.put(TR_PREDICTOR, 2)
            bw.put(sb - 2, 3)
            encode_image_data(bw, img, tw, th, o, st, 'sub')
            st_add(st, 'pred_bits', sb)
        elif t == 'color':
            sb = o.get('color_bits', 4)
            cur, img, tw, th = color_forward(cur, cw, h, sb, o, st)
            bw.put(TR_COLOR, 2)
            bw.put(sb - 2, 3)
            encode_image_data(bw, img, tw, th, o, st, 'sub')
            st_add(st, 'color_bits', sb)
        elif t == 'subtract_green':
            bw.put(TR_SUBGREEN, 2)
            cur = [(p & 0xff00ff00) | ((((p >> 16) - (p >> 8)) & 255) << 16) | ((p - (p >> 8)) & 255)
                   for p in cur]
        elif t == 'color_indexing':
            pal = make_palette(cur, o)
            cur2, cw2, wb = color_index_forward(cur, cw, h, pal, o, st)
            bw.put(TR_INDEX, 2)
            bw.put(len(pal) - 1, 8)
            delta = [pal[0]] + [sub_px(pal[k], pal[k - 1]) for k in range(1, len(pal))]
            encode_image_data(bw, delta, len(pal), 1, o, st, 'sub')
            cur, cw = cur2, cw2
        else:
            raise ValueError('unknown transform ' + t)
        order.append(t)
    bw.put(0, 1)
    if st is not None and order:
        st.setdefault('transform_orders', set()).add(','.join(order))
    encode_image_data(bw, cur, cw, h, o, st, 'main')
    return bw.getvalue()


# ----------------------------------------------------------- VP8L decoding
# A straightforward decoder used to check every lossless stream this tool
# writes (it follows RFC 9649 independently of the encoder's choices).

class BitReader:
    __slots__ = ('d', 'i', 'acc', 'nb')

    def __init__(self, data):
        self.d = data
        self.i = 0
        self.acc = 0
        self.nb = 0

    def fill(self, n):
        while self.nb < n:
            if self.i < len(self.d):
                self.acc |= self.d[self.i] << self.nb
            self.i += 1
            self.nb += 8

    def read(self, n):
        if n == 0:
            return 0
        if self.nb < n:
            self.fill(n)
        v = self.acc & ((1 << n) - 1)
        self.acc >>= n
        self.nb -= n
        return v

    def consumed_bits(self):
        return self.i * 8 - self.nb


class HDecoder:
    __slots__ = ('single', 'table', 'maxlen')

    def __init__(self, lengths):
        nz = [s for s, l in enumerate(lengths) if l]
        if not nz:
            raise VP8LError('prefix code without symbols')
        if len(nz) == 1:
            self.single = nz[0]
            return
        self.single = None
        maxlen = max(lengths)
        if sum(1 << (maxlen - lengths[s]) for s in nz) != 1 << maxlen:
            raise VP8LError('prefix code is not a complete tree')
        codes = canonical_codes(lengths)
        self.maxlen = maxlen
        if maxlen <= 12:
            table = [None] * (1 << maxlen)
            for s in nz:
                l = lengths[s]
                r = rev_bits(codes[s], l)
                for f in range(1 << (maxlen - l)):
                    table[r | (f << l)] = (s, l)
        else:
            table = {(lengths[s], codes[s]): s for s in nz}
        self.table = table

    def read(self, br):
        if self.single is not None:
            return self.single
        if isinstance(self.table, dict):
            code = 0
            for l in range(1, self.maxlen + 1):
                code = (code << 1) | br.read(1)
                s = self.table.get((l, code))
                if s is not None:
                    return s
            raise VP8LError('invalid prefix code')
        if br.nb < self.maxlen:
            br.fill(self.maxlen)
        s, l = self.table[br.acc & ((1 << self.maxlen) - 1)]
        br.acc >>= l
        br.nb -= l
        return s


def read_prefix_code(br, size):
    lengths = [0] * size
    if br.read(1):
        ns = br.read(1) + 1
        first8 = br.read(1)
        s0 = br.read(8 if first8 else 1)
        if s0 >= size:
            raise VP8LError('simple code symbol out of range')
        lengths[s0] = 1
        if ns == 2:
            s1 = br.read(8)
            if s1 >= size:
                raise VP8LError('simple code symbol out of range')
            lengths[s1] = 1
        return HDecoder(lengths)
    ncl = br.read(4) + 4
    cll = [0] * 19
    for k in range(ncl):
        cll[CL_ORDER[k]] = br.read(3)
    cld = HDecoder(cll)
    if br.read(1):
        nbits = 2 + 2 * br.read(3)
        max_symbol = 2 + br.read(nbits)
        if max_symbol > size:
            raise VP8LError('max_symbol larger than alphabet')
    else:
        max_symbol = size
    sym = 0
    prev = 8
    while sym < size:
        if max_symbol == 0:
            break
        max_symbol -= 1
        c = cld.read(br)
        if c < 16:
            lengths[sym] = c
            sym += 1
            if c:
                prev = c
        else:
            if c == 16:
                rep = 3 + br.read(2)
                val = prev
            elif c == 17:
                rep = 3 + br.read(3)
                val = 0
            else:
                rep = 11 + br.read(7)
                val = 0
            if sym + rep > size:
                raise VP8LError('code length repeat past alphabet end')
            for _ in range(rep):
                lengths[sym] = val
                sym += 1
    return HDecoder(lengths)


def read_value(br, code):
    if code < 4:
        return code + 1
    eb = (code - 2) >> 1
    return ((2 + (code & 1)) << eb) + br.read(eb) + 1


def decode_image_data(br, w, h, main):
    cb = 0
    if br.read(1):
        cb = br.read(4)
        if not 1 <= cb <= 11:
            raise VP8LError('bad colour cache bits')
    csize = (1 << cb) if cb else 0
    gid = None
    ngroups = 1
    pb = mw = 0
    if main and br.read(1):
        pb = br.read(3) + 2
        mw = div_up(w, 1 << pb)
        ent = decode_image_data(br, mw, div_up(h, 1 << pb), False)
        gid = [(p >> 8) & 0xffff for p in ent]
        ngroups = max(gid) + 1
    groups = []
    for _ in range(ngroups):
        groups.append([read_prefix_code(br, 280 + csize), read_prefix_code(br, 256),
                       read_prefix_code(br, 256), read_prefix_code(br, 256),
                       read_prefix_code(br, 40)])
    n = w * h
    px = [0] * n
    cache = [0] * csize
    shift = 32 - cb
    dist_tab = []
    for xi, yi in DIST_MAP:
        d = xi + yi * w
        dist_tab.append(d if d >= 1 else 1)
    i = 0
    while i < n:
        if gid is None:
            G = groups[0]
        else:
            y, x = divmod(i, w)
            G = groups[gid[(y >> pb) * mw + (x >> pb)]]
        s = G[0].read(br)
        if s < 256:
            r = G[1].read(br)
            b = G[2].read(br)
            a = G[3].read(br)
            p = (a << 24) | (r << 16) | (s << 8) | b
            px[i] = p
            if csize:
                cache[((p * 0x1e35a7bd) & 0xffffffff) >> shift] = p
            i += 1
        elif s < 280:
            length = read_value(br, s - 256)
            dcode = read_value(br, G[4].read(br))
            dist = dcode - 120 if dcode > 120 else dist_tab[dcode - 1]
            if dist > i or i + length > n:
                raise VP8LError('backward reference out of range')
            for j in range(i, i + length):
                p = px[j - dist]
                px[j] = p
                if csize:
                    cache[((p * 0x1e35a7bd) & 0xffffffff) >> shift] = p
            i += length
        else:
            k = s - 280
            if k >= csize:
                raise VP8LError('colour cache index out of range')
            px[i] = cache[k]
            i += 1
    return px


def vp8l_decode(data, w=None, h=None):
    """-> (w, h, ARGB list).  With w/h given, data is a bare image-stream."""
    br = BitReader(data)
    if w is None:
        if br.read(8) != 0x2f:
            raise VP8LError('bad VP8L signature')
        w = br.read(14) + 1
        h = br.read(14) + 1
        br.read(1)
        if br.read(3) != 0:
            raise VP8LError('bad VP8L version')
    xs = w
    trs = []
    seen = set()
    while br.read(1):
        t = br.read(2)
        if t in seen:
            raise VP8LError('transform used twice')
        seen.add(t)
        if t in (TR_PREDICTOR, TR_COLOR):
            sb = br.read(3) + 2
            img = decode_image_data(br, div_up(xs, 1 << sb), div_up(h, 1 << sb), False)
            trs.append((t, xs, sb, img))
        elif t == TR_SUBGREEN:
            trs.append((t, xs))
        else:
            n = br.read(8) + 1
            pal = decode_image_data(br, n, 1, False)
            for k in range(1, n):
                pal[k] = add_px(pal[k], pal[k - 1])
            wb = index_bits(n)
            trs.append((t, xs, n, pal, wb))
            xs = div_up(xs, 1 << wb)
    px = decode_image_data(br, xs, h, True)
    if br.consumed_bits() > len(data) * 8:
        raise VP8LError('read past the end of the data')
    for tr in reversed(trs):
        t, tw = tr[0], tr[1]
        if t == TR_PREDICTOR:
            px = inv_predictor(px, tw, h, tr[2], tr[3])
        elif t == TR_COLOR:
            px = inv_color(px, tw, h, tr[2], tr[3])
        elif t == TR_SUBGREEN:
            px = [(p & 0xff00ff00) | ((((p >> 16) + (p >> 8)) & 255) << 16) | ((p + (p >> 8)) & 255)
                  for p in px]
        else:
            px = inv_index(px, tw, h, tr[2], tr[3], tr[4])
    return w, h, px


def inv_predictor(res, w, h, sb, img):
    tw = div_up(w, 1 << sb)
    out = [0] * (w * h)
    for y in range(h):
        row = y * w
        if y == 0:
            out[0] = add_px(res[0], 0xff000000)
            for x in range(1, w):
                out[x] = add_px(res[x], out[x - 1])
            continue
        out[row] = add_px(res[row], out[row - w])
        mrow = (y >> sb) * tw
        for x in range(1, w):
            i = row + x
            m = (img[mrow + (x >> sb)] >> 8) & 255
            if m > 13:
                raise VP8LError('bad predictor mode')
            out[i] = add_px(res[i], PREDICTORS[m](out[i - 1], out[i - w], out[i - w + 1], out[i - w - 1]))
    return out


def inv_color(px, w, h, sb, img):
    tw = div_up(w, 1 << sb)
    out = [0] * (w * h)
    for y in range(h):
        row = y * w
        crow = (y >> sb) * tw
        for x in range(w):
            c = img[crow + (x >> sb)]
            g2r = _s8(c & 255)
            g2b = _s8((c >> 8) & 255)
            r2b = _s8((c >> 16) & 255)
            p = px[row + x]
            g = _s8((p >> 8) & 255)
            r = (((p >> 16) & 255) + ((g2r * g) >> 5)) & 255
            b = ((p & 255) + ((g2b * g) >> 5) + ((r2b * _s8(r)) >> 5)) & 255
            out[row + x] = (p & 0xff00ff00) | (r << 16) | b
    return out


def inv_index(px, w, h, n, pal, wb):
    pw = div_up(w, 1 << wb)
    bits = 8 >> wb
    mask = (1 << bits) - 1
    sub = (1 << wb) - 1
    out = [0] * (w * h)
    for y in range(h):
        for x in range(w):
            g = (px[y * pw + (x >> wb)] >> 8) & 255
            k = (g >> ((x & sub) * bits)) & mask
            out[y * w + x] = pal[k] if k < n else 0
    return out


# ===========================================================================
# VP8 (RFC 6386) - key frames only

# Tables copied from RFC 6386: kf_bmode_prob [10][10][9] (11.5),
# coeff_update_probs [4][8][3][11] (13.4), default_coeff_probs (13.5),
# flattened in C order.
KF_BMODE_PROB = bytes.fromhex(
    'e7783059737178987098b3407eaa762e465faf458f505552489b67383a0aabdabd110d98'
    '90470a26abd590221a721a11a32cc3150aad791850c31a3e2c4055aa2e371388a021ce47'
    '3f14087272d00c09e251280b60b6541d102486b7598962656aa59448bb64829d6f204b50'
    '4266a7634a3e28ea80293509b2f18d1a086b684f0c1bd9ff5711074a2b1a9249a631179d'
    '412669a033341f73805744472c72330fba172f290e6eb6b71511c2422d1966c5bd171216'
    '585893962a2e2dc4cd2b61b775552623b33d2735c8571a152be8ab3822336872661d5d4d'
    '6b36201a3301512b1f271c55ab3aa55a6240221674ce17222ba64944196a1640ab24e172'
    '2213156684bc104c7c3e124e5f5539323033c165239fd76f592e6f3c941facdbe415126f'
    '70714d55b3ff267872282a01c4f5d10a196d6450082b9a01331a47582b1d8ca6d5252b9a'
    '3d3f1e9b432d4401d18e4e4e10ff8022c5ab29280566d3b70401dd333211a8d1c0171952'
    '7d622a58685575af525f543559806471652d4b4f7b2f338051ab01391105476639352931'
    '7315020a66ffa6170626210d7939491a0155290a438a4d6e5a2f72651d100a558065c41a'
    '39120a6666d522142b75140f24a38044011a8a1f24ab1ba6262ce543573aa952731a3bb3'
    '3f3b5ab43ba65d499a282815748fd12227af392e161880013611252f0f10b722df312db7'
    '2e1121b706620f20b7412049731c801780cd2803097333c01206df572509733b4d40152f'
    '68372cda09363582e2405a46cd2829171a39363970b8052926a6d51e221a8598740a2086'
    '4b200c33c0ffa02b33271335dd1a722049ff1f0941ea020f017649581f2343665537ba55'
    '3815176f3bcd2d25c03726467c4966012262663d472522351ff3c0453c472649771cde25'
    '442d8022012f0bf5ab3e1113469255373e464b0f090940ffb87710252b259a64a355a001'
    '3f095c881c4020c95556061c0540ff19f8013808118489ff3774803a0f145287391a7928'
    'a4321f899a851923da33672c83837b1f069e5628408794e02db780161a1183f09a0e01d1'
    '530c0d36c0ff442f1c2d10155b40de0701c53815279b3c8a1766d5551a555580802092ab'
    '120b073f90ab0404f6231b0a92aeab0c1a80be502363b4507e362d557e2f57b033291420'
    '654b808b769274805538290fb0ec5525093e9224131eabff611b14471e117776ff11128a'
    '65263c8a37462b1a8e8a2d3d3edb0151bc4020291475978e1415a370130c3dc380300418'
)
COEFF_UPDATE_PROBS = bytes.fromhex(
    'ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff'
    'b0f6ffffffffffffffffffdff1fcfffffffffffffffff9fdfdffffffffffffffff'
    'fff4fcffffffffffffffffeafefefffffffffffffffffdffffffffffffffffffff'
    'fff6feffffffffffffffffeffdfefffffffffffffffffefffeffffffffffffffff'
    'fff8fefffffffffffffffffbfffeffffffffffffffffffffffffffffffffffffff'
    'fffdfefffffffffffffffffbfefefffffffffffffffffefffeffffffffffffffff'
    'fffefdfffefffffffffffffafffefffefffffffffffffeffffffffffffffffffff'
    'ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff'
    'd9ffffffffffffffffffffe1fcf1fdfffffeffffffffeafaf1fafdfffdfeffffff'
    'fffeffffffffffffffffffdffefeffffffffffffffffeefdfefeffffffffffffff'
    'fff8fefffffffffffffffff9feffffffffffffffffffffffffffffffffffffffff'
    'fffdfffffffffffffffffff7feffffffffffffffffffffffffffffffffffffffff'
    'fffdfefffffffffffffffffcffffffffffffffffffffffffffffffffffffffffff'
    'fffefefffffffffffffffffdffffffffffffffffffffffffffffffffffffffffff'
    'fffefdfffffffffffffffffafffffffffffffffffffffeffffffffffffffffffff'
    'ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff'
    'bafbfaffffffffffffffffeafbf4fefffffffffffffffbfbf3fdfefffeffffffff'
    'fffdfeffffffffffffffffecfdfefffffffffffffffffbfdfdfefeffffffffffff'
    'fffefefffffffffffffffffefefeffffffffffffffffffffffffffffffffffffff'
    'fffefffffffffffffffffffefefffffffffffffffffffeffffffffffffffffffff'
    'fffffffffffffffffffffffeffffffffffffffffffffffffffffffffffffffffff'
    'ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff'
    'ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff'
    'ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff'
    'f8fffffffffffffffffffffafefcfefffffffffffffff8fef9fdffffffffffffff'
    'fffdfdfffffffffffffffff6fdfdfffffffffffffffffcfefbfefeffffffffffff'
    'fffefcfffffffffffffffff8fefdfffffffffffffffffdfffefeffffffffffffff'
    'fffbfefffffffffffffffff5fbfefffffffffffffffffdfdfeffffffffffffffff'
    'fffbfdfffffffffffffffffcfdfefffffffffffffffffffeffffffffffffffffff'
    'fffcfffffffffffffffffff9fffefffffffffffffffffffffeffffffffffffffff'
    'fffffdfffffffffffffffffaffffffffffffffffffffffffffffffffffffffffff'
    'fffffffffffffffffffffffeffffffffffffffffffffffffffffffffffffffffff'
)
DEFAULT_COEFF_PROBS = bytes.fromhex(
    '808080808080808080808080808080808080808080808080808080808080808080'
    'fd88feffe4db8080808080bd81f2ffe3d5ffdb8080806a7ee3fcd6d1ffff808080'
    '0162f8ffece2ffff808080b585eefeddeaff9a8080804e86caf7c6b4ffdb808080'
    '01b9f9fff3ff8080808080b896f7ffece080808080804d6ed8ffece68080808080'
    '0165fbfff1ff8080808080aa8bf1fcecd1ffff8080802574c4f3e4ffffff808080'
    '01ccfefff5ff8080808080cfa0faffee8080808080806667e7ffd3ab8080808080'
    '0198fcfff0ff8080808080b187f3ffeae180808080805081d3ffc2e08080808080'
    '0101ff8080808080808080f601ff8080808080808080ff80808080808080808080'
    'c623eddfc1bba2a0919b3e832dc6ddacb0dc9dfcdd01442f92d095a7dda2ffdf80'
    '0195f1ffdde0ffff808080b88deafddedcffc78080805163b5f2b0bef9caffff80'
    '0181e8fdd6c5f2c4ffff806379d2fac9c6ffca808080175ba3f2aabbf7d2ffff80'
    '01c8f6ffeaff80808080806db2f1ffe7f5ffff8080802c82c9fdcdc0ffff808080'
    '0184effbdbd1ffa58080805e88e1fbdabeffff8080801664aef5baa1ffc7808080'
    '01b6f9ffe8eb80808080807c8ff1ffe3ea8080808080234db5fbc1d3ffcd808080'
    '019df7ffece7ffff808080798debffe1e3ffff8080802d63bcfbc3d9ffe0808080'
    '0101fbffd5ff8080808080cb01f8ffff8080808080808901b1ffe0ff8080808080'
    'fd09f8fbcfd0ffc0808080af0de0f3c1b9f9c6ffff804911abdda1b3eca7ffea80'
    '015ff7fdd4b7ffff808080ef5af4fad3d1ffff8080809b4dc3f8bcc3ffff808080'
    '0118effbdadbffcd808080c933dbffc4ba8080808080452ebeefc9daffe4808080'
    '01bffbffff808080808080dfa5f9ffd5ff80808080808d7cf8ffff808080808080'
    '0110f8ffff808080808080be24e6ffecff80808080809501ff8080808080808080'
    '01e2ff8080808080808080f7c0ff8080808080808080f080ff8080808080808080'
    '0186fcffff808080808080d53efaffff808080808080375dff8080808080808080'
    '808080808080808080808080808080808080808080808080808080808080808080'
    'ca18d5ebbabfdca0f0afff7e26b6e8a9b8e4aeffbb803d2e8adb97b2f0aaffd880'
    '0170e6fac7bff79fffff80a66de4fcd3d7ffae808080274da2e8acb4f5b2ffff80'
    '0134dcf6c6c7f9dcffff807c4abff3b7c1faddffff80184782db9aaaf3b6ffff80'
    '01b6e1f9dbf0ffe08080809596e2fcd8cdffab8080801c6caaf2b7c2fedfffff80'
    '0151e6fccccbffc08080807b66d1f7bcc4ffe9808080145f99f3a4adffcb808080'
    '01def8ffd8d58080808080a8aff6fcebcdffff8080802f74d7ffd3d4ffff808080'
    '0179ecfdd4d6ffff8080808d54d5fcc9caffdb8080802a50a0f0a2b9ffcd808080'
    '0101ff8080808080808080f401ff8080808080808080ee01ff8080808080808080'
)
# dc_qlookup / ac_qlookup, RFC 6386 14.1
DC_QLOOKUP = (
    4, 5, 6, 7, 8, 9, 10, 10, 11, 12, 13, 14, 15, 16, 17, 17,
    18, 19, 20, 20, 21, 21, 22, 22, 23, 23, 24, 25, 25, 26, 27, 28,
    29, 30, 31, 32, 33, 34, 35, 36, 37, 37, 38, 39, 40, 41, 42, 43,
    44, 45, 46, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58,
    59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74,
    75, 76, 76, 77, 78, 79, 80, 81, 82, 83, 84, 85, 86, 87, 88, 89,
    91, 93, 95, 96, 98, 100, 101, 102, 104, 106, 108, 110, 112, 114, 116, 118,
    122, 124, 126, 128, 130, 132, 134, 136, 138, 140, 143, 145, 148, 151, 154, 157,
)
AC_QLOOKUP = (
    4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19,
    20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35,
    36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51,
    52, 53, 54, 55, 56, 57, 58, 60, 62, 64, 66, 68, 70, 72, 74, 76,
    78, 80, 82, 84, 86, 88, 90, 92, 94, 96, 98, 100, 102, 104, 106, 108,
    110, 112, 114, 116, 119, 122, 125, 128, 131, 134, 137, 140, 143, 146, 149, 152,
    155, 158, 161, 164, 167, 170, 173, 177, 181, 185, 189, 193, 197, 201, 205, 209,
    213, 217, 221, 225, 229, 234, 239, 245, 249, 254, 259, 264, 269, 274, 279, 284,
)
assert len(KF_BMODE_PROB) == 900 and len(COEFF_UPDATE_PROBS) == 1056
assert len(DEFAULT_COEFF_PROBS) == 1056

ZIGZAG = (0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15)
BANDS = (0, 1, 2, 3, 6, 4, 5, 6, 6, 6, 6, 6, 6, 6, 6, 7)
PCAT = ((159,), (165, 145), (173, 148, 140), (176, 155, 140, 135),
        (180, 157, 141, 134, 130),
        (254, 254, 243, 230, 196, 177, 153, 140, 133, 130, 129))
CAT_BASE = (5, 7, 11, 19, 35, 67)

DC_PRED, V_PRED, H_PRED, TM_PRED, B_PRED = range(5)
B_DC, B_TM, B_VE, B_HE, B_LD, B_RD, B_VR, B_VL, B_HD, B_HU = range(10)
YMODE_NAMES = ('DC', 'V', 'H', 'TM', 'B')
BMODE_NAMES = ('B_DC', 'B_TM', 'B_VE', 'B_HE', 'B_LD', 'B_RD', 'B_VR', 'B_VL', 'B_HD', 'B_HU')
KF_YMODE_TREE = (-B_PRED, 2, 4, 6, -DC_PRED, -V_PRED, -H_PRED, -TM_PRED)
KF_YMODE_PROB = (145, 156, 163, 128)
UV_MODE_TREE = (-DC_PRED, 2, -V_PRED, 4, -H_PRED, -TM_PRED)
KF_UV_MODE_PROB = (142, 114, 183)
BMODE_TREE = (-B_DC, 2, -B_TM, 4, -B_VE, 6, 8, 12, -B_HE, 10, -B_RD, -B_VR,
              -B_LD, 14, -B_VL, 16, -B_HD, -B_HU)
MB_SEGMENT_TREE = (2, 4, -0, -1, -2, -3)
IMPLIED_BMODE = {DC_PRED: B_DC, V_PRED: B_VE, H_PRED: B_HE, TM_PRED: B_TM}

_TREE_PATHS = {}


def tree_path(tree, value):
    key = (tree, value)
    if key in _TREE_PATHS:
        return _TREE_PATHS[key]

    def rec(node):
        for b in (0, 1):
            e = tree[node + b]
            if e <= 0:
                if -e == value:
                    return [(node, b)]
            else:
                r = rec(e)
                if r is not None:
                    return [(node, b)] + r
        return None
    p = rec(0)
    if p is None:
        raise ValueError('value not in tree')
    _TREE_PATHS[key] = p
    return p


class BoolEncoder:
    """RFC 6386 section 7.3 boolean entropy encoder."""

    def __init__(self):
        self.out = bytearray()
        self.range = 255
        self.bottom = 0
        self.bit_count = 24

    def _carry(self):
        i = len(self.out) - 1
        while i >= 0 and self.out[i] == 255:
            self.out[i] = 0
            i -= 1
        self.out[i] += 1

    def put(self, prob, bit):
        split = 1 + (((self.range - 1) * prob) >> 8)
        if bit:
            self.bottom = (self.bottom + split) & 0xffffffff
            self.range -= split
        else:
            self.range = split
        while self.range < 128:
            self.range <<= 1
            if self.bottom & 0x80000000:
                self._carry()
            self.bottom = (self.bottom << 1) & 0xffffffff
            self.bit_count -= 1
            if self.bit_count == 0:
                self.out.append(self.bottom >> 24)
                self.bottom &= 0xffffff
                self.bit_count = 8

    def lit(self, v, n):
        for k in range(n - 1, -1, -1):
            self.put(128, (v >> k) & 1)

    def tree(self, tree, probs, value):
        for node, b in tree_path(tree, value):
            self.put(probs[node >> 1], b)

    def flush(self):
        c = self.bit_count
        v = self.bottom
        if v & (1 << (32 - c)):
            self._carry()
        v = (v << (c & 7)) & 0xffffffff
        c >>= 3
        while c > 0:
            v = (v << 8) & 0xffffffff
            c -= 1
        for _ in range(4):
            self.out.append(v >> 24)
            v = (v << 8) & 0xffffffff
        return bytes(self.out)


class Quant:
    __slots__ = ('q', 'y1dc', 'y1ac', 'y2dc', 'y2ac', 'uvdc', 'uvac')


def vp8_quant(q, d):
    def ci(v):
        return 0 if v < 0 else 127 if v > 127 else v
    Q = Quant()
    Q.q = q
    Q.y1dc = DC_QLOOKUP[ci(q + d.get('ydc', 0))]
    Q.y1ac = AC_QLOOKUP[ci(q)]
    Q.y2dc = DC_QLOOKUP[ci(q + d.get('y2dc', 0))] * 2
    Q.y2ac = max(8, AC_QLOOKUP[ci(q + d.get('y2ac', 0))] * 155 // 100)
    Q.uvdc = min(132, DC_QLOOKUP[ci(q + d.get('uvdc', 0))])
    Q.uvac = AC_QLOOKUP[ci(q + d.get('uvac', 0))]
    return Q


_DCT = [[(0.5 if k == 0 else math.sqrt(0.5)) * math.cos(math.pi * (2 * n + 1) * k / 8)
         for n in range(4)] for k in range(4)]
_WHT = ((1, 1, 1, 1), (1, 1, -1, -1), (1, -1, -1, 1), (1, -1, 1, -1))


def fdct(res):
    """Forward 4x4 transform matching the scale of the VP8 inverse DCT
    (coefficient = 2 x orthonormal DCT).  Index 4*v + u."""
    T = [[sum(res[n * 4 + m] * _DCT[u][m] for m in range(4)) for u in range(4)] for n in range(4)]
    return [2.0 * sum(_DCT[v][n] * T[n][u] for n in range(4)) for v in range(4) for u in range(4)]


def fwht(dc):
    T = [[sum(_WHT[i][k] * dc[k * 4 + j] for k in range(4)) for j in range(4)] for i in range(4)]
    return [sum(T[i][k] * _WHT[k][j] for k in range(4)) / 2.0 for i in range(4) for j in range(4)]


def idct(inp):
    """RFC 6386 14.4 short_idct4x4llm_c (exact integer arithmetic)."""
    c1k = 20091
    s1k = 35468
    tmp = [0] * 16
    for i in range(4):
        a1 = inp[i] + inp[8 + i]
        b1 = inp[i] - inp[8 + i]
        t1 = (inp[4 + i] * s1k) >> 16
        t2 = inp[12 + i] + ((inp[12 + i] * c1k) >> 16)
        c1 = t1 - t2
        t1 = inp[4 + i] + ((inp[4 + i] * c1k) >> 16)
        t2 = (inp[12 + i] * s1k) >> 16
        d1 = t1 + t2
        tmp[i] = a1 + d1
        tmp[12 + i] = a1 - d1
        tmp[4 + i] = b1 + c1
        tmp[8 + i] = b1 - c1
    out = [0] * 16
    for i in range(4):
        r = 4 * i
        a1 = tmp[r] + tmp[r + 2]
        b1 = tmp[r] - tmp[r + 2]
        t1 = (tmp[r + 1] * s1k) >> 16
        t2 = tmp[r + 3] + ((tmp[r + 3] * c1k) >> 16)
        c1 = t1 - t2
        t1 = tmp[r + 1] + ((tmp[r + 1] * c1k) >> 16)
        t2 = (tmp[r + 3] * s1k) >> 16
        d1 = t1 + t2
        out[r] = (a1 + d1 + 4) >> 3
        out[r + 3] = (a1 - d1 + 4) >> 3
        out[r + 1] = (b1 + c1 + 4) >> 3
        out[r + 2] = (b1 - c1 + 4) >> 3
    return out


def iwht(inp):
    """RFC 6386 14.3 vp8_short_inv_walsh4x4_c."""
    tmp = [0] * 16
    for i in range(4):
        a1 = inp[i] + inp[12 + i]
        b1 = inp[4 + i] + inp[8 + i]
        c1 = inp[4 + i] - inp[8 + i]
        d1 = inp[i] - inp[12 + i]
        tmp[i] = a1 + b1
        tmp[4 + i] = c1 + d1
        tmp[8 + i] = a1 - b1
        tmp[12 + i] = d1 - c1
    out = [0] * 16
    for i in range(4):
        r = 4 * i
        a1 = tmp[r] + tmp[r + 3]
        b1 = tmp[r + 1] + tmp[r + 2]
        c1 = tmp[r + 1] - tmp[r + 2]
        d1 = tmp[r] - tmp[r + 3]
        out[r] = (a1 + b1 + 3) >> 3
        out[r + 1] = (c1 + d1 + 3) >> 3
        out[r + 2] = (a1 - b1 + 3) >> 3
        out[r + 3] = (d1 - c1 + 3) >> 3
    return out


def quant(x, q):
    v = int(abs(x) / q + 0.5)
    if v > 2048:
        v = 2048
    return -v if x < 0 else v


def rgb_to_yuv420(px, w, h):
    """BT.601 limited range.  Planes padded to whole macroblocks by edge
    replication."""
    mbw = (w + 15) >> 4
    mbh = (h + 15) >> 4
    Ws, Hs, Wc, Hc = mbw * 16, mbh * 16, mbw * 8, mbh * 8
    Y = [0] * (Ws * Hs)
    for y in range(Hs):
        sy = min(y, h - 1) * w
        for x in range(Ws):
            p = px[sy + min(x, w - 1)]
            r, g, b = (p >> 16) & 255, (p >> 8) & 255, p & 255
            Y[y * Ws + x] = clamp255(int(16.5 + 0.256788 * r + 0.504129 * g + 0.097906 * b))
    cw, ch = (w + 1) >> 1, (h + 1) >> 1
    U = [0] * (Wc * Hc)
    V = [0] * (Wc * Hc)
    for cy in range(Hc):
        for cx in range(Wc):
            sx0, sy0 = min(cx, cw - 1) * 2, min(cy, ch - 1) * 2
            rs = gs = bs = n = 0
            for yy in (sy0, sy0 + 1):
                if yy >= h:
                    continue
                for xx in (sx0, sx0 + 1):
                    if xx >= w:
                        continue
                    p = px[yy * w + xx]
                    rs += (p >> 16) & 255
                    gs += (p >> 8) & 255
                    bs += p & 255
                    n += 1
            r, g, b = rs / n, gs / n, bs / n
            U[cy * Wc + cx] = clamp255(int(128.5 - 0.148223 * r - 0.290993 * g + 0.439216 * b))
            V[cy * Wc + cx] = clamp255(int(128.5 + 0.439216 * r - 0.367788 * g - 0.071427 * b))
    return Y, U, V, Ws, Hs, Wc, Hc, mbw, mbh


def yuv_to_rgb_fancy(Y, U, V, w, h, ystride, cstride):
    """Approximate BT.601 conversion with bilinear (9-3-3-1) chroma
    upsampling.  Used only to compare against a decoder's RGB output."""
    cw, ch = (w + 1) >> 1, (h + 1) >> 1
    out = []
    for y in range(h):
        cy0 = (y - 1) >> 1 if y & 1 == 0 else y >> 1
        cy1 = cy0 + 1
        wy0 = 0.25 if y & 1 == 0 else 0.75
        cy0c = min(max(cy0, 0), ch - 1)
        cy1c = min(max(cy1, 0), ch - 1)
        for x in range(w):
            cx0 = (x - 1) >> 1 if x & 1 == 0 else x >> 1
            wx0 = 0.25 if x & 1 == 0 else 0.75
            cx0c = min(max(cx0, 0), cw - 1)
            cx1c = min(max(cx0 + 1, 0), cw - 1)

            def samp(P):
                return ((P[cy0c * cstride + cx0c] * wx0 + P[cy0c * cstride + cx1c] * (1 - wx0)) * wy0 +
                        (P[cy1c * cstride + cx0c] * wx0 + P[cy1c * cstride + cx1c] * (1 - wx0)) * (1 - wy0))
            u = samp(U) - 128.0
            v = samp(V) - 128.0
            yy = 1.164383 * (Y[y * ystride + x] - 16)
            r = clamp255(int(yy + 1.596027 * v + 0.5))
            g = clamp255(int(yy - 0.391762 * u - 0.812968 * v + 0.5))
            b = clamp255(int(yy + 2.017232 * u + 0.5))
            out.append(0xff000000 | (r << 16) | (g << 8) | b)
    return out


def pred_mb(mode, n, top, left, corner, ha, hl):
    if mode == DC_PRED:
        sh = 3 if n == 8 else 4
        if ha and hl:
            v = (sum(top) + sum(left) + n) >> (sh + 1)
        elif ha:
            v = (sum(top) + (n >> 1)) >> sh
        elif hl:
            v = (sum(left) + (n >> 1)) >> sh
        else:
            v = 128
        return [v] * (n * n)
    if mode == V_PRED:
        return list(top) * n
    if mode == H_PRED:
        return [left[r] for r in range(n) for _ in range(n)]
    return [clamp255(left[r] + top[c] - corner) for r in range(n) for c in range(n)]


def _avg3(x, y, z):
    return (x + y + y + z + 2) >> 2


def _avg2(x, y):
    return (x + y + 1) >> 1


def pred_sub(mode, A, L, P):
    """RFC 6386 12.3 subblock_intra_predict.  A: 8 pixels above (4 above
    plus 4 above-right), L: 4 left, P: above-left.  Row-major 4x4 result."""
    if mode == B_DC:
        return [(sum(A[:4]) + sum(L) + 4) >> 3] * 16
    if mode == B_TM:
        return [clamp255(L[r] + A[c] - P) for r in range(4) for c in range(4)]
    if mode == B_VE:
        Ap = [P] + list(A)
        row = [_avg3(Ap[c], Ap[c + 1], Ap[c + 2]) for c in range(4)]
        return row * 4
    if mode == B_HE:
        Lp = [P] + list(L)
        vals = [_avg3(Lp[r], Lp[r + 1], Lp[r + 2]) for r in range(3)] + [_avg3(L[2], L[3], L[3])]
        return [vals[r] for r in range(4) for _ in range(4)]
    B = [0] * 16
    E = (L[3], L[2], L[1], L[0], P, A[0], A[1], A[2], A[3])

    def e3(i):
        return _avg3(E[i - 1], E[i], E[i + 1])

    def e2(i):
        return _avg2(E[i], E[i + 1])

    def a3(i):
        return _avg3(A[i - 1], A[i], A[i + 1])

    def a2(i):
        return _avg2(A[i], A[i + 1])

    def s(r, c, v):
        B[r * 4 + c] = v
    if mode == B_LD:
        for r in range(4):
            for c in range(4):
                k = r + c
                s(r, c, _avg3(A[k], A[k + 1], A[k + 2]) if k < 6 else _avg3(A[6], A[7], A[7]))
    elif mode == B_RD:
        for r in range(4):
            for c in range(4):
                s(r, c, e3(4 - r + c))
    elif mode == B_VR:
        s(3, 0, e3(2))
        s(2, 0, e3(3))
        v = e3(4); s(3, 1, v); s(1, 0, v)
        v = e2(4); s(2, 1, v); s(0, 0, v)
        v = e3(5); s(3, 2, v); s(1, 1, v)
        v = e2(5); s(2, 2, v); s(0, 1, v)
        v = e3(6); s(3, 3, v); s(1, 2, v)
        v = e2(6); s(2, 3, v); s(0, 2, v)
        s(1, 3, e3(7))
        s(0, 3, e2(7))
    elif mode == B_VL:
        s(0, 0, a2(0))
        s(1, 0, a3(1))
        v = a2(1); s(2, 0, v); s(0, 1, v)
        v = a3(2); s(1, 1, v); s(3, 0, v)
        v = a2(2); s(2, 1, v); s(0, 2, v)
        v = a3(3); s(3, 1, v); s(1, 2, v)
        v = a2(3); s(2, 2, v); s(0, 3, v)
        v = a3(4); s(3, 2, v); s(1, 3, v)
        s(2, 3, a3(5))
        s(3, 3, a3(6))
    elif mode == B_HD:
        s(3, 0, e2(0))
        s(3, 1, e3(1))
        v = e2(1); s(2, 0, v); s(3, 2, v)
        v = e3(2); s(2, 1, v); s(3, 3, v)
        v = e2(2); s(2, 2, v); s(1, 0, v)
        v = e3(3); s(2, 3, v); s(1, 1, v)
        v = e2(3); s(1, 2, v); s(0, 0, v)
        v = e3(4); s(1, 3, v); s(0, 1, v)
        s(0, 2, e3(5))
        s(0, 3, e3(6))
    elif mode == B_HU:
        s(0, 0, _avg2(L[0], L[1]))
        s(0, 1, _avg3(L[0], L[1], L[2]))
        v = _avg2(L[1], L[2]); s(0, 2, v); s(1, 0, v)
        v = _avg3(L[1], L[2], L[3]); s(0, 3, v); s(1, 1, v)
        v = _avg2(L[2], L[3]); s(1, 2, v); s(2, 0, v)
        v = _avg3(L[2], L[3], L[3]); s(1, 3, v); s(2, 1, v)
        for r, c in ((2, 2), (2, 3), (3, 0), (3, 1), (3, 2), (3, 3)):
            s(r, c, L[3])
    else:
        raise ValueError('bad subblock mode')
    return B


def _sse(a, b):
    s = 0
    for x, y in zip(a, b):
        d = x - y
        s += d * d
    return s


def code_i16(src, pred, Q):
    Xs = []
    for b in range(16):
        bx, by = (b & 3) * 4, (b >> 2) * 4
        res = [src[(by + r) * 16 + bx + c] - pred[(by + r) * 16 + bx + c] for r in range(4) for c in range(4)]
        Xs.append(fdct(res))
    W = fwht([X[0] for X in Xs])
    y2 = [quant(W[0], Q.y2dc)] + [quant(W[k], Q.y2ac) for k in range(1, 16)]
    dcr = iwht([y2[0] * Q.y2dc] + [y2[k] * Q.y2ac for k in range(1, 16)])
    rec = [0] * 256
    levs = []
    for b in range(16):
        bx, by = (b & 3) * 4, (b >> 2) * 4
        lev = [0] + [quant(Xs[b][k], Q.y1ac) for k in range(1, 16)]
        rr = idct([dcr[b]] + [lev[k] * Q.y1ac for k in range(1, 16)])
        for r in range(4):
            for c in range(4):
                i = (by + r) * 16 + bx + c
                rec[i] = clamp255(pred[i] + rr[r * 4 + c])
        levs.append(lev)
    return y2, levs, rec


def code_bpred(src, top, tr, left, corner, Q, sel, rng, off):
    local = [0] * 256
    modes = []
    levs = []
    for b in range(16):
        sx, sy = b & 3, b >> 2
        if sy == 0:
            A = top[4 * sx:4 * sx + 4] + (top[4 * sx + 4:4 * sx + 8] if sx < 3 else tr)
        else:
            base = (4 * sy - 1) * 16 + 4 * sx
            A = local[base:base + 4] + (local[base + 4:base + 8] if sx < 3 else tr)
        if sx == 0:
            L = left[4 * sy:4 * sy + 4]
        else:
            L = [local[(4 * sy + k) * 16 + 4 * sx - 1] for k in range(4)]
        if sy == 0:
            P = corner if sx == 0 else top[4 * sx - 1]
        else:
            P = left[4 * sy - 1] if sx == 0 else local[(4 * sy - 1) * 16 + 4 * sx - 1]
        sb = [src[(4 * sy + r) * 16 + 4 * sx + c] for r in range(4) for c in range(4)]
        if sel == 'cycle':
            m = (b + off) % 10
        elif sel == 'random':
            m = rng.randrange(10)
        elif isinstance(sel, int):
            m = sel
        else:
            m = min(range(10), key=lambda mm: _sse(sb, pred_sub(mm, A, L, P)))
        pred = pred_sub(m, A, L, P)
        X = fdct([sb[k] - pred[k] for k in range(16)])
        lev = [quant(X[0], Q.y1dc)] + [quant(X[k], Q.y1ac) for k in range(1, 16)]
        rr = idct([lev[0] * Q.y1dc] + [lev[k] * Q.y1ac for k in range(1, 16)])
        for r in range(4):
            for c in range(4):
                local[(4 * sy + r) * 16 + 4 * sx + c] = clamp255(pred[r * 4 + c] + rr[r * 4 + c])
        modes.append(m)
        levs.append(lev)
    return modes, levs, local


def code_chroma(src, pred, Q):
    levs = []
    rec = [0] * 64
    for b in range(4):
        bx, by = (b & 1) * 4, (b >> 1) * 4
        X = fdct([src[(by + r) * 8 + bx + c] - pred[(by + r) * 8 + bx + c] for r in range(4) for c in range(4)])
        lev = [quant(X[0], Q.uvdc)] + [quant(X[k], Q.uvac) for k in range(1, 16)]
        rr = idct([lev[0] * Q.uvdc] + [lev[k] * Q.uvac for k in range(1, 16)])
        for r in range(4):
            for c in range(4):
                i = (by + r) * 8 + bx + c
                rec[i] = clamp255(pred[i] + rr[r * 4 + c])
        levs.append(lev)
    return levs, rec


def tok_block(ev, ptype, ctx, lev, first):
    """Appends the token decisions of one block to ev as (prob index, bit)
    pairs; a negative index -p means the fixed probability p.  Returns 1 if
    the block has a non-zero coefficient (the neighbour context)."""
    zz = [lev[ZIGZAG[i]] for i in range(16)]
    last = -1
    for i in range(15, first - 1, -1):
        if zz[i]:
            last = i
            break
    base = ptype * 264
    if last < 0:
        ev.append((base + (BANDS[first] * 3 + ctx) * 11, 0))
        return 0
    prev_zero = False
    for i in range(first, last + 1):
        v = zz[i]
        a = abs(v)
        pi = base + (BANDS[i] * 3 + ctx) * 11
        if not prev_zero:
            ev.append((pi, 1))                 # not EOB
        if a == 0:
            ev.append((pi + 1, 0))             # DCT_0
            ctx = 0
            prev_zero = True
            continue
        ev.append((pi + 1, 1))
        if a == 1:
            ev.append((pi + 2, 0))
        else:
            ev.append((pi + 2, 1))
            if a <= 4:
                ev.append((pi + 3, 0))
                if a == 2:
                    ev.append((pi + 4, 0))
                else:
                    ev.append((pi + 4, 1))
                    ev.append((pi + 5, 1 if a == 4 else 0))
            else:
                ev.append((pi + 3, 1))
                if a <= 10:
                    ev.append((pi + 6, 0))
                    if a <= 6:
                        ev.append((pi + 7, 0))
                        cat = 0
                    else:
                        ev.append((pi + 7, 1))
                        cat = 1
                else:
                    ev.append((pi + 6, 1))
                    if a <= 34:
                        ev.append((pi + 8, 0))
                        if a <= 18:
                            ev.append((pi + 9, 0))
                            cat = 2
                        else:
                            ev.append((pi + 9, 1))
                            cat = 3
                    else:
                        ev.append((pi + 8, 1))
                        if a <= 66:
                            ev.append((pi + 10, 0))
                            cat = 4
                        else:
                            ev.append((pi + 10, 1))
                            cat = 5
                extra = a - CAT_BASE[cat]
                probs = PCAT[cat]
                nb = len(probs)
                for k in range(nb):
                    ev.append((-probs[k], (extra >> (nb - 1 - k)) & 1))
        ev.append((-128, 1 if v < 0 else 0))  # sign
        ctx = 1 if a == 1 else 2
        prev_zero = False
    if last < 15:
        ev.append((base + (BANDS[last + 1] * 3 + ctx) * 11, 0))   # EOB
    return 1


def _bitcost(p, n0, n1):
    pr = p / 256.0
    return -(n0 * math.log2(pr) + n1 * math.log2(1.0 - pr))


def vp8_encode(px, w, h, p, st=None):
    """Key-frame VP8 bitstream for the RGB of px.  Returns (frame bytes,
    (Y, U, V) reconstruction cropped to w x h, i.e. the decoder's output
    before loop filtering)."""
    if st is None:
        st = {}
    Ys, Us, Vs, Ws, Hs, Wc, Hc, mbw, mbh = rgb_to_yuv420(px, w, h)
    ry = [0] * (Ws * Hs)
    ru = [0] * (Wc * Hc)
    rv = [0] * (Wc * Hc)
    rng = random.Random(p.get('seed', 1))
    q = p.get('q', 40)
    deltas = p.get('deltas', {})
    seg = p.get('segments')
    nmb = mbw * mbh
    if seg:
        absmode = seg.get('abs', True)
        qs = [max(0, min(127, v if absmode else q + v)) for v in seg['q']]
        quants = [vp8_quant(qq, deltas) for qq in qs]
        kind = seg.get('map', 'tiles')
        if kind == 'random':
            r2 = random.Random(9)
            segmap = [r2.randrange(4) for _ in range(nmb)]
        else:
            segmap = [((k % mbw) + (k // mbw) * 2) % 4 for k in range(nmb)]
    else:
        quants = [vp8_quant(q, deltas)]
        segmap = [0] * nmb
    policy = p.get('modes', 'best')
    bsel = p.get('bmodes', 'best')
    uvpol = p.get('uvmodes', 'best')
    mbs = []
    for mby in range(mbh):
        for mbx in range(mbw):
            k = mby * mbw + mbx
            Q = quants[segmap[k]]
            x0, y0 = mbx * 16, mby * 16
            ha, hl = mby > 0, mbx > 0
            src = [Ys[(y0 + r) * Ws + x0 + c] for r in range(16) for c in range(16)]
            if ha:
                rowp = (y0 - 1) * Ws
                top = ry[rowp + x0:rowp + x0 + 16]
                tr = ry[rowp + x0 + 16:rowp + x0 + 20] if mbx < mbw - 1 else [ry[rowp + x0 + 15]] * 4
            else:
                top = [127] * 16
                tr = [127] * 4
            left = [ry[(y0 + r) * Ws + x0 - 1] for r in range(16)] if hl else [129] * 16
            corner = 127 if not ha else (129 if not hl else ry[(y0 - 1) * Ws + x0 - 1])
            if policy == 'dc':
                ymode = DC_PRED
            elif policy == 'bpred':
                ymode = B_PRED
            elif policy == 'cycle':
                ymode = (k + p.get('cycle_offset', 0)) % 5
            elif policy == 'random':
                ymode = rng.randrange(5)
            elif isinstance(policy, int):
                ymode = policy
            else:
                ymode = min(range(4), key=lambda m: _sse(src, pred_mb(m, 16, top, left, corner, ha, hl)))
            y2 = None
            bmodes = None
            if ymode == B_PRED or policy == 'best':
                bm, blev, brec = code_bpred(src, top, tr, left, corner, Q,
                                            'cycle' if policy == 'cycle' else bsel, rng, k * 3)
            if ymode != B_PRED:
                pr = pred_mb(ymode, 16, top, left, corner, ha, hl)
                y2, ylev, yrec = code_i16(src, pr, Q)
                if policy == 'best':
                    lam = Q.y1ac * Q.y1ac
                    ci = _sse(src, yrec) + lam * (sum(1 for l in ylev for v in l if v) + sum(1 for v in y2 if v) + 2)
                    cb = _sse(src, brec) + lam * (sum(1 for l in blev for v in l if v) + 8)
                    if cb < ci:
                        ymode = B_PRED
                        y2 = None
            if ymode == B_PRED:
                bmodes, ylev, yrec = bm, blev, brec
            for r in range(16):
                ry[(y0 + r) * Ws + x0:(y0 + r) * Ws + x0 + 16] = yrec[r * 16:r * 16 + 16]
            # chroma
            cx0, cy0 = mbx * 8, mby * 8
            cpl = []
            for S, R in ((Us, ru), (Vs, rv)):
                csrc = [S[(cy0 + r) * Wc + cx0 + c] for r in range(8) for c in range(8)]
                ctop = R[(cy0 - 1) * Wc + cx0:(cy0 - 1) * Wc + cx0 + 8] if ha else [127] * 8
                cleft = [R[(cy0 + r) * Wc + cx0 - 1] for r in range(8)] if hl else [129] * 8
                ccor = 127 if not ha else (129 if not hl else R[(cy0 - 1) * Wc + cx0 - 1])
                cpl.append((csrc, ctop, cleft, ccor))
            if uvpol == 'dc' or policy == 'dc':
                uvmode = DC_PRED
            elif uvpol == 'cycle' or policy == 'cycle':
                uvmode = (k + p.get('cycle_offset', 0)) % 4
            elif uvpol == 'random' or policy == 'random':
                uvmode = rng.randrange(4)
            else:
                uvmode = min(range(4), key=lambda m: sum(
                    _sse(cs, pred_mb(m, 8, ct, cl, cc, ha, hl)) for cs, ct, cl, cc in cpl))
            uvl = []
            for (csrc, ctop, cleft, ccor), R in zip(cpl, (ru, rv)):
                levs, rec = code_chroma(csrc, pred_mb(uvmode, 8, ctop, cleft, ccor, ha, hl), Q)
                uvl.append(levs)
                for r in range(8):
                    R[(cy0 + r) * Wc + cx0:(cy0 + r) * Wc + cx0 + 8] = rec[r * 8:r * 8 + 8]
            first = 0 if ymode == B_PRED else 1
            allzero = (not any(v for l in ylev for v in l[first:]) and not any(v for l in uvl[0] for v in l)
                       and not any(v for l in uvl[1] for v in l) and not (y2 and any(y2)))
            mbs.append({'ymode': ymode, 'bmodes': bmodes, 'uvmode': uvmode, 'y2': y2, 'y': ylev,
                        'u': uvl[0], 'v': uvl[1], 'skip': bool(p.get('skip', True) and allzero),
                        'seg': segmap[k]})
            st_add(st, 'ymodes', YMODE_NAMES[ymode])
            st_add(st, 'uvmodes', YMODE_NAMES[uvmode])
            if bmodes:
                for m in bmodes:
                    st_add(st, 'bmodes', BMODE_NAMES[m])
    if st is not None:
        for mb in mbs:
            if mb['skip']:
                continue
            blocks = list(mb['y']) + list(mb['u']) + list(mb['v']) + ([mb['y2']] if mb['y2'] else [])
            for lev in blocks:
                for v in lev:
                    a = abs(v)
                    if a:
                        st_add(st, 'dct_tokens', 'DCT_%d' % a if a <= 4 else
                               'cat%d' % (1 + sum(1 for base in CAT_BASE[1:] if a >= base)))
                        st_max(st, 'max_abs_level', a)
    # ---- tokens
    nparts = 1 << p.get('log2_parts', 0)
    parts = [[] for _ in range(nparts)]
    above_y = [0] * (mbw * 4)
    above_u = [0] * (mbw * 2)
    above_v = [0] * (mbw * 2)
    above_y2 = [0] * mbw
    for mby in range(mbh):
        ev = parts[mby % nparts]
        left_y = [0] * 4
        left_u = [0] * 2
        left_v = [0] * 2
        left_y2 = 0
        for mbx in range(mbw):
            mb = mbs[mby * mbw + mbx]
            has_y2 = mb['ymode'] != B_PRED
            if mb['skip']:
                if has_y2:
                    above_y2[mbx] = left_y2 = 0
                for i in range(4):
                    above_y[mbx * 4 + i] = left_y[i] = 0
                for i in range(2):
                    above_u[mbx * 2 + i] = left_u[i] = above_v[mbx * 2 + i] = left_v[i] = 0
                st_inc(st, 'skipped_mbs')
                continue
            if has_y2:
                nz = tok_block(ev, 1, above_y2[mbx] + left_y2, mb['y2'], 0)
                above_y2[mbx] = left_y2 = nz
                yt, first = 0, 1
            else:
                yt, first = 3, 0
            for b in range(16):
                sx, sy = b & 3, b >> 2
                nz = tok_block(ev, yt, above_y[mbx * 4 + sx] + left_y[sy], mb['y'][b], first)
                above_y[mbx * 4 + sx] = left_y[sy] = nz
            for levs, ab, lf in ((mb['u'], above_u, left_u), (mb['v'], above_v, left_v)):
                for b in range(4):
                    sx, sy = b & 1, b >> 1
                    nz = tok_block(ev, 2, ab[mbx * 2 + sx] + lf[sy], levs[b], 0)
                    ab[mbx * 2 + sx] = lf[sy] = nz
    # ---- probability updates
    probs = list(DEFAULT_COEFF_PROBS)
    updates = {}
    pu = p.get('prob_update', 'none')
    if pu == 'auto':
        n0 = [0] * 1056
        n1 = [0] * 1056
        for evl in parts:
            for idx, bit in evl:
                if idx >= 0:
                    if bit:
                        n1[idx] += 1
                    else:
                        n0[idx] += 1
        for idx in range(1056):
            if n0[idx] + n1[idx] == 0:
                continue
            newp = max(1, min(255, int(round(256.0 * n0[idx] / (n0[idx] + n1[idx])))))
            up = COEFF_UPDATE_PROBS[idx]
            gain = (_bitcost(probs[idx], n0[idx], n1[idx]) - _bitcost(newp, n0[idx], n1[idx])
                    - 8 - _bitcost(up, 0, 1) + _bitcost(up, 1, 0))
            if gain > 0 and newp != probs[idx]:
                updates[idx] = newp
    elif pu in ('random', 'all'):
        r3 = random.Random(p.get('prob_seed', 4))
        for idx in range(1056):
            if pu == 'all' or r3.random() < 0.08:
                updates[idx] = r3.randint(1, 255)
    for idx, v in updates.items():
        probs[idx] = v
    st_max(st, 'prob_updates', len(updates))
    # ---- first partition
    be = BoolEncoder()
    be.lit(0, 1)                                 # color_space
    be.lit(p.get('clamping_type', 0), 1)
    if seg:
        be.lit(1, 1)                             # segmentation_enabled
        be.lit(1, 1)                             # update_mb_segmentation_map
        be.lit(1, 1)                             # update_segment_feature_data
        be.lit(1 if seg.get('abs', True) else 0, 1)   # segment_feature_mode (1 = absolute)
        for v in seg['q']:
            if v:
                be.lit(1, 1)
                be.lit(abs(v), 7)
                be.lit(1 if v < 0 else 0, 1)
            else:
                be.lit(0, 1)
        for v in seg.get('lf', [0, 0, 0, 0]):
            if v:
                be.lit(1, 1)
                be.lit(abs(v), 6)
                be.lit(1 if v < 0 else 0, 1)
            else:
                be.lit(0, 1)
        cnt = [segmap.count(i) for i in range(4)]
        sp = seg.get('probs')
        if sp is None:
            def pr(a, b):
                return max(1, min(255, (256 * a) // max(1, a + b)))
            sp = [pr(cnt[0] + cnt[1], cnt[2] + cnt[3]), pr(cnt[0], cnt[1]), pr(cnt[2], cnt[3])]
        for v in sp:
            if v != 255:
                be.lit(1, 1)
                be.lit(v, 8)
            else:
                be.lit(0, 1)
        st_inc(st, 'segmentation')
    else:
        be.lit(0, 1)
    be.lit(p.get('filter_type', 0), 1)
    be.lit(p.get('filter_level', 0), 6)
    be.lit(p.get('sharpness', 0), 3)
    lfd = p.get('lf_deltas')
    if lfd:
        be.lit(1, 1)
        be.lit(1, 1)
        for v in list(lfd[0]) + list(lfd[1]):
            if v:
                be.lit(1, 1)
                be.lit(abs(v), 6)
                be.lit(1 if v < 0 else 0, 1)
            else:
                be.lit(0, 1)
    else:
        be.lit(0, 1)
    be.lit(p.get('log2_parts', 0), 2)
    be.lit(q, 7)
    for key in ('ydc', 'y2dc', 'y2ac', 'uvdc', 'uvac'):
        d = deltas.get(key, 0)
        if d:
            be.lit(1, 1)
            be.lit(abs(d), 4)
            be.lit(1 if d < 0 else 0, 1)
        else:
            be.lit(0, 1)
    be.lit(p.get('refresh_entropy', 0), 1)
    for idx in range(1056):
        if idx in updates:
            be.put(COEFF_UPDATE_PROBS[idx], 1)
            be.lit(updates[idx], 8)
        else:
            be.put(COEFF_UPDATE_PROBS[idx], 0)
    skip_on = p.get('skip', True)
    be.lit(1 if skip_on else 0, 1)
    if skip_on:
        ns = sum(1 for mb in mbs if mb['skip'])
        psf = max(1, min(254, (256 * (nmb - ns)) // nmb))
        be.lit(psf, 8)
    above_b = [B_DC] * (mbw * 4)
    for mby in range(mbh):
        left_b = [B_DC] * 4
        for mbx in range(mbw):
            mb = mbs[mby * mbw + mbx]
            if seg:
                be.tree(MB_SEGMENT_TREE, sp, mb['seg'])
            if skip_on:
                be.put(psf, 1 if mb['skip'] else 0)
            be.tree(KF_YMODE_TREE, KF_YMODE_PROB, mb['ymode'])
            if mb['ymode'] == B_PRED:
                for b in range(16):
                    sx, sy = b & 3, b >> 2
                    A = above_b[mbx * 4 + sx]
                    L = left_b[sy]
                    o9 = (A * 10 + L) * 9
                    m = mb['bmodes'][b]
                    be.tree(BMODE_TREE, KF_BMODE_PROB[o9:o9 + 9], m)
                    above_b[mbx * 4 + sx] = m
                    left_b[sy] = m
                    st_add(st, 'bmode_contexts', (A, L))
            else:
                im = IMPLIED_BMODE[mb['ymode']]
                for i in range(4):
                    above_b[mbx * 4 + i] = im
                    left_b[i] = im
            be.tree(UV_MODE_TREE, KF_UV_MODE_PROB, mb['uvmode'])
    first = be.flush()
    pdata = []
    for evl in parts:
        pe = BoolEncoder()
        for idx, bit in evl:
            pe.put(probs[idx] if idx >= 0 else -idx, bit)
        pdata.append(pe.flush())
    if len(first) >= 1 << 19:
        raise ValueError('first partition too large')
    tag = 0 | (p.get('version', 0) << 1) | (1 << 4) | (len(first) << 5)
    hdr = bytes([tag & 255, (tag >> 8) & 255, (tag >> 16) & 255]) + b'\x9d\x01\x2a'
    hdr += u16(w | (p.get('hscale', 0) << 14)) + u16(h | (p.get('vscale', 0) << 14))
    frame = hdr + first + b''.join(u24(len(d)) for d in pdata[:-1]) + b''.join(pdata)
    st_add(st, 'partitions', nparts)
    st_add(st, 'q', q)
    cw, ch = (w + 1) >> 1, (h + 1) >> 1
    Yc = [ry[y * Ws + x] for y in range(h) for x in range(w)]
    Uc = [ru[y * Wc + x] for y in range(ch) for x in range(cw)]
    Vc = [rv[y * Wc + x] for y in range(ch) for x in range(cw)]
    return frame, (Yc, Uc, Vc)


# ===========================================================================
# ALPH, RIFF container, animation

def alpha_filter(alpha, w, h, method):
    """Forward ALPH filtering (RFC 9649 2.7.1.2)."""
    out = bytearray(w * h)
    for y in range(h):
        for x in range(w):
            i = y * w + x
            if method == 0 or (x == 0 and y == 0):
                pred = 0
            elif y == 0:
                pred = alpha[i - 1]
            elif x == 0:
                pred = alpha[i - w]
            elif method == 1:
                pred = alpha[i - 1]
            elif method == 2:
                pred = alpha[i - w]
            else:
                pred = clamp255(alpha[i - 1] + alpha[i - w] - alpha[i - w - 1])
            out[i] = (alpha[i] - pred) & 255
    return bytes(out)


def alpha_unfilter(f, w, h, method):
    a = bytearray(w * h)
    for y in range(h):
        for x in range(w):
            i = y * w + x
            if method == 0 or (x == 0 and y == 0):
                pred = 0
            elif y == 0:
                pred = a[i - 1]
            elif x == 0:
                pred = a[i - w]
            elif method == 1:
                pred = a[i - 1]
            elif method == 2:
                pred = a[i - w]
            else:
                pred = clamp255(a[i - 1] + a[i - w] - a[i - w - 1])
            a[i] = (f[i] + pred) & 255
    return bytes(a)


def alph_payload(alpha, w, h, comp, filt, pre, vo, st, verify):
    """ALPH chunk payload.  vo: VP8L options for compression 1."""
    f = alpha_filter(alpha, w, h, filt)
    if comp == 0:
        data = f
    else:
        junk = vo.get('alpha_junk')
        rng = random.Random(31)
        pix = []
        for v in f:
            if junk:
                pix.append((rng.randrange(256) << 24) | (rng.randrange(256) << 16) | (v << 8) | rng.randrange(256))
            else:
                pix.append(0xff000000 | (v << 8))
        data = vp8l_encode(pix, w, h, vo, st, header=False)
        if verify:
            _, _, dp = vp8l_decode(data, w, h)
            if bytes((q >> 8) & 255 for q in dp) != f:
                raise AssertionError('ALPH lossless round trip failed')
    payload = bytes([(pre << 4) | (filt << 2) | comp]) + data
    if verify:
        back = alpha_unfilter(f, w, h, filt)
        if back != bytes(alpha):
            raise AssertionError('alpha filter round trip failed')
    return payload


def chunk(fourcc, payload):
    d = fourcc + u32(len(payload)) + payload
    if len(payload) & 1:
        d += b'\0'
    return d


def riff(chunks):
    body = b'WEBP' + b''.join(chunks)
    return b'RIFF' + u32(len(body)) + body


def vp8x_chunk(w, h, icc=False, alpha=False, exif=False, xmp=False, anim=False):
    f = (0x20 if icc else 0) | (0x10 if alpha else 0) | (0x08 if exif else 0) | \
        (0x04 if xmp else 0) | (0x02 if anim else 0)
    return chunk(b'VP8X', bytes([f, 0, 0, 0]) + u24(w - 1) + u24(h - 1))


def anim_chunk(bgra, loops):
    return chunk(b'ANIM', bytes(bgra) + u16(loops))


def anmf_chunk(x, y, w, h, dur, blend, dispose, frame_chunks):
    if x & 1 or y & 1:
        raise ValueError('ANMF offsets must be even')
    flags = (0 if blend else 2) | (1 if dispose else 0)
    return chunk(b'ANMF', u24(x // 2) + u24(y // 2) + u24(w - 1) + u24(h - 1) + u24(dur) +
                 bytes([flags]) + b''.join(frame_chunks))


def make_icc():
    """A small, structurally valid ICC v2 display profile (synthetic: D50
    white point, sRGB-like primaries, gamma 2.2 curves).  Decoders under
    test ignore it."""
    def s15(v):
        return struct.pack('>i', int(round(v * 65536)))

    def xyz(x, y, z):
        return b'XYZ ' + b'\0' * 4 + s15(x) + s15(y) + s15(z)

    curv = b'curv' + b'\0' * 4 + struct.pack('>I', 1) + struct.pack('>H', 563) + b'\0\0'
    desc_txt = b'GVG test profile\0'
    desc = b'desc' + b'\0' * 4 + struct.pack('>I', len(desc_txt)) + desc_txt + b'\0' * (4 + 4 + 2 + 1 + 67)
    cprt = b'text' + b'\0' * 4 + b'No copyright, test data\0'
    tags = [(b'desc', desc), (b'cprt', cprt), (b'wtpt', xyz(0.9642, 1.0, 0.8249)),
            (b'rXYZ', xyz(0.4361, 0.2225, 0.0139)), (b'gXYZ', xyz(0.3851, 0.7169, 0.0971)),
            (b'bXYZ', xyz(0.1431, 0.0606, 0.7141)), (b'rTRC', curv), (b'gTRC', curv), (b'bTRC', curv)]
    table = b''
    data = b''
    off = 128 + 4 + 12 * len(tags)
    for sig, body in tags:
        while (off + len(data)) & 3:
            data += b'\0'
        table += sig + struct.pack('>II', off + len(data), len(body))
        data += body
    while (off + len(data)) & 3:
        data += b'\0'
    size = off + len(data)
    hdr = struct.pack('>I', size) + b'none' + struct.pack('>I', 0x02100000) + b'mntr' + b'RGB ' + b'XYZ '
    hdr += struct.pack('>6H', 2026, 1, 1, 0, 0, 0) + b'acsp' + b'MSFT' + b'\0' * 4 + b'\0' * 8 + b'\0' * 8
    hdr += struct.pack('>I', 0) + s15(0.9642) + s15(1.0) + s15(0.8249) + b'\0' * 4 + b'\0' * 16 + b'\0' * 28
    assert len(hdr) == 128
    return hdr + struct.pack('>I', len(tags)) + table + data


def make_exif():
    """Little-endian TIFF/Exif block with one ImageDescription entry (no
    orientation tag, so nothing should rotate)."""
    txt = b'GVG WebP test\0'
    ifd = u16(1) + u16(0x010e) + u16(2) + u32(len(txt)) + u32(8 + 2 + 12 + 4) + u32(0)
    return b'II*\0' + u32(8) + ifd + txt


def make_xmp():
    return ('<?xpacket begin="﻿" id="W5M0MpCehiHzreSzNTczkc9d"?>'
            '<x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF '
            'xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">'
            '<rdf:Description rdf:about="" xmlns:dc="http://purl.org/dc/elements/1.1/">'
            '<dc:title><rdf:Alt><rdf:li xml:lang="x-default">GVG WebP test</rdf:li></rdf:Alt>'
            '</dc:title></rdf:Description></rdf:RDF></x:xmpmeta><?xpacket end="w"?>').encode('utf-8')


def compose_animation(cw, ch, frames):
    """Composes decoded frames per RFC 9649 2.7.2.  frames: list of dicts
    with x, y, w, h, dur, blend (True = alpha-blend), dispose, px (ARGB,
    the frame as decoded, or its source for lossy frames) and lossy (RGB
    approximate).  Returns list of (dur, canvas ARGB, mask)."""
    canvas = [0] * (cw * ch)
    mask = bytearray(cw * ch)
    out = []
    prev = None
    for f in frames:
        if prev is not None and prev['dispose']:
            for yy in range(prev['h']):
                base = (prev['y'] + yy) * cw + prev['x']
                for xx in range(prev['w']):
                    canvas[base + xx] = 0
                    mask[base + xx] = 0
        fl = 1 if f.get('lossy') else 0
        for yy in range(f['h']):
            base = (f['y'] + yy) * cw + f['x']
            for xx in range(f['w']):
                s = f['px'][yy * f['w'] + xx]
                ci = base + xx
                sa = s >> 24
                if not f['blend'] or sa == 255:
                    canvas[ci] = s
                    mask[ci] = fl
                elif sa == 0:
                    d = canvas[ci]
                    if d >> 24 == 0:
                        canvas[ci] = 0
                else:
                    d = canvas[ci]
                    da = d >> 24
                    if da == 0:
                        # the formula gives the source exactly, but integer
                        # implementations round here too: approximate
                        canvas[ci] = s
                        mask[ci] = 2
                    else:
                        ba = sa + da * (255 - sa) / 255.0
                        rgb = 0
                        for sh in (16, 8, 0):
                            v = (((s >> sh) & 255) * sa + ((d >> sh) & 255) * da * (255 - sa) / 255.0) / ba
                            rgb |= clamp255(int(v + 0.5)) << sh
                        canvas[ci] = (clamp255(int(ba + 0.5)) << 24) | rgb
                        mask[ci] = 2
        out.append((f['dur'], list(canvas), bytes(mask)))
        prev = f
    return out


# ===========================================================================
# test pictures

def gen_smooth(w, h, rng, alpha='opaque'):
    ch = []
    for _ in range(3):
        ch.append((rng.uniform(60, 190), rng.uniform(-50, 50), rng.uniform(-50, 50),
                   rng.uniform(0.03, 0.25), rng.uniform(0.03, 0.25), rng.uniform(15, 55),
                   rng.uniform(0, 6.28)))
    px = []
    for y in range(h):
        for x in range(w):
            fx = x / max(w - 1, 1)
            fy = y / max(h - 1, 1)
            v = []
            for a0, ax, ay, kx, ky, amp, ph in ch:
                v.append(clamp255(int(a0 + ax * fx + ay * fy + amp * math.sin(kx * x + ph) * math.cos(ky * y + ph * 0.7))))
            px.append((alpha_val(alpha, x, y, w, h, rng) << 24) | (v[0] << 16) | (v[1] << 8) | v[2])
    return px


def alpha_val(mode, x, y, w, h, rng):
    if mode == 'opaque':
        return 255
    if mode == 'ramp':
        return (x * 255) // max(w - 1, 1)
    if mode == 'vramp':
        return (y * 255) // max(h - 1, 1)
    if mode == 'radial':
        d = math.hypot(x - w / 2.0, y - h / 2.0) / (0.5 * math.hypot(w, h) + 1e-9)
        return clamp255(int(255 * (1.0 - d) * 1.3))
    if mode == 'binary':
        return 255 if ((x >> 3) + (y >> 3)) & 1 else 0
    if mode == 'noise':
        return rng.randrange(256)
    if mode == 'few':
        return (0, 85, 170, 255)[((x // 5) + (y // 3)) % 4]
    if mode == 'zero':
        return 0
    if mode == 'mostly':
        return 255 if (x * 7 + y * 3) % 11 else rng.randrange(255)
    raise ValueError(mode)


def gen_noise(w, h, rng, levels=256, alpha='opaque'):
    step = 255 // (levels - 1) if levels > 1 else 0
    px = []
    for y in range(h):
        for x in range(w):
            r = rng.randrange(levels) * step
            g = rng.randrange(levels) * step
            b = rng.randrange(levels) * step
            px.append((alpha_val(alpha, x, y, w, h, rng) << 24) | (r << 16) | (g << 8) | b)
    return px


def gen_palette(w, h, rng, n, alpha=False):
    cols = set()
    while len(cols) < n:
        a = rng.choice((0, 64, 128, 200, 255)) if alpha else 255
        c = (a << 24) | rng.getrandbits(24)
        if a == 0:
            c = 0
        cols.add(c)
    cols = sorted(cols)
    rng.shuffle(cols)
    px = [cols[0]] * (w * h)
    for _ in range(max(4, (w * h) // 40)):
        c = rng.choice(cols)
        x0, y0 = rng.randrange(w), rng.randrange(h)
        x1, y1 = min(w, x0 + rng.randint(1, max(1, w // 3))), min(h, y0 + rng.randint(1, max(1, h // 3)))
        for y in range(y0, y1):
            for x in range(x0, x1):
                px[y * w + x] = c
    # make sure every colour appears
    spots = list(range(w * h))
    rng.shuffle(spots)
    for k, c in enumerate(cols):
        if c not in px and k < len(spots):
            px[spots[k]] = c
    return px


def gen_tiles(w, h, rng, tw, th, alpha='opaque'):
    tile = [(alpha_val(alpha, x, y, tw, th, rng) << 24) | rng.getrandbits(24)
            for y in range(th) for x in range(tw)]
    return [tile[(y % th) * tw + (x % tw)] for y in range(h) for x in range(w)]


def gen_mapcopy(w, h, rng):
    """Random noise with planted 4-pixel copies, one for every one of the 120
    distance-map offsets (needs w > 16 so the 2D offsets are distinct).  Each
    copy gets its own fresh source so no other distance matches."""
    px = [0xff000000 | rng.getrandbits(24) for _ in range(w * h)]
    used = bytearray(w * h)
    pos = 8 * w + 9
    for xi, yi in DIST_MAP:
        d = xi + yi * w
        while True:
            src = range(pos - d, pos - d + 4)
            dst = range(pos - 1, pos + 5)
            if not any(used[i] for i in src) and not any(used[i] for i in dst):
                break
            pos += 1
        for i in src:
            px[i] = 0xff000000 | rng.getrandbits(24)
            used[i] = 1
        for k in range(4):
            px[pos + k] = px[pos + k - d]
        for i in dst:
            used[i] = 1
        pos += 6
    assert pos < w * h
    return px


def gen_far(w, h, rng):
    """Grey picture with 32-pixel random segments copied over distances in
    every LZ77 distance prefix range from 22 to 39 (needs w*h > 786k)."""
    n = w * h
    px = [0xff808080] * n
    used = bytearray(n)
    k = 0
    for p in range(39, 21, -1):
        eb = (p - 2) >> 1
        lo = ((2 + (p & 1)) << eb) + 1
        hi = ((2 + (p & 1)) << eb) + (1 << eb)
        code = min((lo + hi) // 2, lo + 50)
        d = code - 120
        while True:
            a = 64 + k * 80
            k += 1
            if a + 32 <= n and a + d + 32 <= n and not any(used[a:a + 32]) and not any(used[a + d:a + d + 32]):
                break
            if a + d + 32 > n:
                raise ValueError('picture too small for distance prefix %d' % p)
        seg = [0xff000000 | rng.getrandbits(24) for _ in range(32)]
        px[a:a + 32] = seg
        px[a + d:a + d + 32] = seg
        for i in list(range(a - 1, a + 33)) + list(range(a + d - 1, a + d + 33)):
            used[i] = 1
    return px


def gen_photo(w, h, rng, alpha='opaque'):
    px = gen_smooth(w, h, rng, alpha)
    out = []
    for p in px:
        n = rng.randint(-6, 6)
        r = clamp255(((p >> 16) & 255) + n)
        g = clamp255(((p >> 8) & 255) + n)
        b = clamp255((p & 255) + rng.randint(-4, 4))
        out.append((p & 0xff000000) | (r << 16) | (g << 8) | b)
    return out


def gen_shapes(w, h, rng, alpha='opaque'):
    """Smooth background with hard-edged shapes (lossy B_PRED material)."""
    px = gen_smooth(w, h, rng, alpha)
    for _ in range(max(2, (w * h) // 600)):
        c = rng.getrandbits(24)
        x0, y0 = rng.randrange(w), rng.randrange(h)
        rad = rng.randint(2, max(3, min(w, h) // 3))
        for y in range(max(0, y0 - rad), min(h, y0 + rad)):
            for x in range(max(0, x0 - rad), min(w, x0 + rad)):
                if (x - x0) ** 2 + (y - y0) ** 2 <= rad * rad:
                    px[y * w + x] = (px[y * w + x] & 0xff000000) | c
    return px


def zero_transparent(px):
    return [0 if (p >> 24) == 0 else p for p in px]


def auto_opts(px, extra=None):
    if len(set(px)) <= 256:
        o = {'transforms': ['color_indexing'], 'lz77': 'hash'}
    else:
        o = {'transforms': ['subtract_green', 'predictor', 'color'], 'pred_bits': 4,
             'color_bits': 5, 'lz77': 'hash'}
    if extra:
        o.update(extra)
    return o


# ===========================================================================
# suite

def _jsonable(v):
    if isinstance(v, bytes):
        return v.decode('latin-1')
    if isinstance(v, list):
        return [_jsonable(x) for x in v]
    if isinstance(v, set):
        try:
            return sorted(v)
        except TypeError:
            return sorted(list(x) if isinstance(x, tuple) else x for x in v)
    if isinstance(v, tuple):
        return [_jsonable(x) for x in v]
    if isinstance(v, dict):
        return {k: _jsonable(x) for k, x in v.items()}
    return v


def _case_stats(st):
    """Per-case encoder statistics for cases.json (long value lists become
    counts; the full sets go into the suite-wide 'features')."""
    out = {}
    for k, v in _jsonable(st).items():
        if isinstance(v, list) and len(v) > 24:
            out[k + '_count'] = len(v)
        else:
            out[k] = v
    return out


class Suite:
    def __init__(self, outdir, seed, verify):
        self.out = outdir
        self.seed = seed
        self.verify = verify
        self.cases = []
        self.rng = random.Random(seed)
        self.feat = {}
        os.makedirs(outdir, exist_ok=True)

    def r(self, tag):
        return random.Random('%d:%s' % (self.seed, tag))

    def _write(self, name, data):
        with open(os.path.join(self.out, name), 'wb') as f:
            f.write(data)

    def _merge(self, st):
        for k, v in st.items():
            if isinstance(v, set):
                self.feat.setdefault(k, set()).update(v)
            elif k.startswith('max'):
                self.feat[k] = max(self.feat.get(k, 0), v)
            else:
                self.feat[k] = self.feat.get(k, 0) + v

    # ------------------------------------------------------------ lossless
    def lossless(self, name, px, w, h, o, container='simple', meta=None, notes=None, extra_case=None):
        if len(px) != w * h:
            raise ValueError('%s: picture is not %dx%d' % (name, w, h))
        st = {}
        bs = vp8l_encode(px, w, h, o, st)
        if self.verify:
            dw, dh, dp = vp8l_decode(bs)
            if (dw, dh) != (w, h) or dp != px:
                bad = sum(1 for a, b in zip(dp, px) if a != b)
                raise AssertionError('%s: VP8L self-decode mismatch (%d pixels)' % (name, bad))
        has_alpha = any((p >> 24) != 255 for p in px)
        if container == 'simple':
            data = riff([chunk(b'VP8L', bs)])
        else:
            data = self.extended([chunk(b'VP8L', bs)], w, h, has_alpha, meta or {})
        self._write(name + '.webp', data)
        self._write(name + '.rgba', rgba_file(w, h, px))
        self._merge(st)
        case = {'file': name + '.webp', 'kind': 'lossless', 'container': container,
                'width': w, 'height': h, 'has_alpha': has_alpha, 'exact': True,
                'sidecars': {'rgba': name + '.rgba'}, 'options': _jsonable(o),
                'stats': _case_stats(st)}
        if meta:
            case['metadata'] = _jsonable(meta)
        if notes:
            case['notes'] = notes
        if extra_case:
            case.update(extra_case)
        self.cases.append(case)

    def extended(self, image_chunks, w, h, alpha, meta):
        """VP8X file around image chunks.  meta keys: icc, exif, xmp,
        unknown (list of (fourcc, payload)), alpha_flag (override),
        early_exif (EXIF before the image), trailing (bytes after RIFF)."""
        icc = meta.get('icc')
        exif = meta.get('exif')
        xmp = meta.get('xmp')
        aflag = meta.get('alpha_flag', alpha)
        ch = [vp8x_chunk(w, h, icc=bool(icc), alpha=aflag, exif=bool(exif), xmp=bool(xmp))]
        if icc:
            ch.append(chunk(b'ICCP', make_icc()))
        if exif and meta.get('early_exif'):
            ch.append(chunk(b'EXIF', make_exif()))
        ch.extend(image_chunks)
        if exif and not meta.get('early_exif'):
            ch.append(chunk(b'EXIF', make_exif()))
        if xmp:
            ch.append(chunk(b'XMP ', make_xmp()))
        for fourcc, payload in meta.get('unknown', ()):
            ch.append(chunk(fourcc, payload))
        data = riff(ch)
        if meta.get('trailing'):
            data += meta['trailing']
        return data

    # ------------------------------------------------------------ lossy
    def lossy(self, name, px, w, h, p, alpha=None, container=None, meta=None, notes=None):
        """alpha: None, or dict(comp, filt, pre, vo) for an ALPH chunk."""
        if len(px) != w * h:
            raise ValueError('%s: picture is not %dx%d' % (name, w, h))
        st = {}
        frame, (Y, U, V) = vp8_encode(px, w, h, p, st)
        chunks = []
        if alpha is not None:
            av = bytes(q >> 24 for q in px)
            chunks.append(chunk(b'ALPH', alph_payload(av, w, h, alpha.get('comp', 1), alpha.get('filt', 0),
                                                       alpha.get('pre', 0), alpha.get('vo', {}), st, self.verify)))
        chunks.append(chunk(b'VP8 ', frame))
        if alpha is None and container != 'extended':
            data = riff(chunks)
            container = 'simple'
        else:
            data = self.extended(chunks, w, h, alpha is not None, meta or {})
            container = 'extended'
        self._write(name + '.webp', data)
        self._write(name + '.src.rgba', rgba_file(w, h, px))
        sidecars = {'src_rgba': name + '.src.rgba'}
        if p.get('filter_level', 0) == 0:
            self._write(name + '.yuv', u32(w) + u32(h) + bytes(Y) + bytes(U) + bytes(V))
            sidecars['yuv'] = name + '.yuv'
        self._merge(st)
        src_rgba = argb_to_rgba(px)
        rec = argb_to_rgba(yuv_to_rgb_fancy(Y, U, V, w, h, w, (w + 1) >> 1))
        amask = [(q >> 24) == 255 for q in px] if alpha is not None else None
        case = {'file': name + '.webp', 'kind': 'lossy_alpha' if alpha is not None else 'lossy',
                'container': container, 'width': w, 'height': h, 'exact': False,
                'alpha_exact': alpha is not None, 'q': p.get('q', 40),
                'psnr_expected': round(min(99.0, psnr(rec, src_rgba, mask=amask)), 2),
                'sidecars': sidecars, 'options': _jsonable(p), 'stats': _case_stats(st)}
        if alpha is not None:
            case['alph'] = _jsonable({k: v for k, v in alpha.items()})
        if meta:
            case['metadata'] = _jsonable(meta)
        if notes:
            case['notes'] = notes
        self.cases.append(case)

    # ------------------------------------------------------------ animation
    def animation(self, name, cw, ch, frames, bg=(0, 0, 0, 0), loops=0, meta=None, notes=None):
        st = {}
        fchunks = []
        comp = []
        finfo = []
        any_alpha = False
        for k, f in enumerate(frames):
            codec = f.get('codec', 'lossless')
            px = f['px']
            fw, fh = f['w'], f['h']
            sub = []
            if codec == 'lossless':
                o = f.get('opts') or auto_opts(px)
                bs = vp8l_encode(px, fw, fh, o, st)
                if self.verify:
                    if vp8l_decode(bs)[2] != px:
                        raise AssertionError('%s frame %d: VP8L self-decode mismatch' % (name, k))
                sub.append(chunk(b'VP8L', bs))
                if any((q >> 24) != 255 for q in px):
                    any_alpha = True
                dpx = px
            else:
                vp = f.get('vp8') or {'q': 30}
                frame, _ = vp8_encode(px, fw, fh, vp, st)
                if codec == 'lossy_alpha':
                    av = bytes(q >> 24 for q in px)
                    a = f.get('alph') or {}
                    sub.append(chunk(b'ALPH', alph_payload(av, fw, fh, a.get('comp', 1), a.get('filt', 0),
                                                           a.get('pre', 0), a.get('vo', {}), st, self.verify)))
                    any_alpha = True
                    dpx = px
                else:
                    dpx = [0xff000000 | (q & 0xffffff) for q in px]
                sub.append(chunk(b'VP8 ', frame))
            if f.get('unknown'):
                sub.append(chunk(b'XYZW', b'frame-level unknown chunk!'))
            fchunks.append(anmf_chunk(f['x'], f['y'], fw, fh, f['dur'], f['blend'], f['dispose'], sub))
            comp.append({'x': f['x'], 'y': f['y'], 'w': fw, 'h': fh, 'dur': f['dur'], 'blend': f['blend'],
                         'dispose': f['dispose'], 'px': dpx, 'lossy': codec != 'lossless'})
            finfo.append({'x': f['x'], 'y': f['y'], 'w': fw, 'h': fh, 'duration': f['dur'],
                          'blend': 'alpha' if f['blend'] else 'none',
                          'dispose': 'background' if f['dispose'] else 'none', 'codec': codec,
                          'unknown_chunk': bool(f.get('unknown'))})
        meta = meta or {}
        icc, exif, xmp = meta.get('icc'), meta.get('exif'), meta.get('xmp')
        chs = [vp8x_chunk(cw, ch, icc=bool(icc), alpha=meta.get('alpha_flag', any_alpha), exif=bool(exif),
                          xmp=bool(xmp), anim=True)]
        if icc:
            chs.append(chunk(b'ICCP', make_icc()))
        chs.append(anim_chunk(bg, loops))
        chs.extend(fchunks)
        if exif:
            chs.append(chunk(b'EXIF', make_exif()))
        if xmp:
            chs.append(chunk(b'XMP ', make_xmp()))
        for fourcc, payload in meta.get('unknown', ()):
            chs.append(chunk(fourcc, payload))
        self._write(name + '.webp', riff(chs))
        composed = compose_animation(cw, ch, comp)
        blob = bytearray(u32(cw) + u32(ch) + u32(len(composed)))
        mblob = bytearray(u32(cw) + u32(ch) + u32(len(composed)))
        exact_frames = []
        for dur, canv, mask in composed:
            blob += u32(dur) + argb_to_rgba(canv)
            mblob += mask
            exact_frames.append(not any(mask))
        self._write(name + '.frames', bytes(blob))
        sidecars = {'frames': name + '.frames'}
        if not all(exact_frames):
            self._write(name + '.fmask', bytes(mblob))
            sidecars['fmask'] = name + '.fmask'
        self._merge(st)
        case = {'file': name + '.webp', 'kind': 'animation', 'container': 'extended',
                'width': cw, 'height': ch, 'exact': all(exact_frames), 'frames_exact': exact_frames,
                'background_bgra': list(bg), 'loop_count': loops, 'frames': finfo,
                'composition': 'canvas starts transparent black; dispose fills transparent black '
                               '(background colour not used)',
                'sidecars': sidecars, 'stats': _case_stats(st)}
        if meta:
            case['metadata'] = _jsonable(meta)
        if notes:
            case['notes'] = notes
        self.cases.append(case)

    def save(self):
        feat = _jsonable(self.feat)
        doc = {'generator': 'tests/webp_enc.py', 'seed': self.seed,
               'specs': ['RFC 9649', 'RFC 6386'],
               'sidecar_formats': {
                   'rgba': 'u32 width, u32 height (LE), then width*height RGBA bytes, straight alpha; '
                           'exact expected output (lossless files)',
                   'src_rgba': 'same layout; the source a lossy file was encoded from (PSNR); alpha '
                               'exact when the file has ALPH',
                   'yuv': 'u32 width, u32 height, Y plane w*h, U and V planes ((w+1)/2)*((h+1)/2); '
                          'exact decoder output of a lossy frame with loop_filter_level 0',
                   'frames': 'u32 canvas width, u32 canvas height, u32 count, then per frame u32 '
                             'duration ms + canvas RGBA (composed, straight alpha)',
                   'fmask': 'u32 width, u32 height, u32 count, then per frame width*height bytes: '
                            '0 exact, 1 RGB from a lossy frame (alpha exact), 2 blended with partial '
                            'source alpha (value per the RFC formula; implementations round differently)'},
               'features': feat, 'count': len(self.cases), 'cases': self.cases}
        with open(os.path.join(self.out, 'cases.json'), 'w', encoding='utf-8') as f:
            json.dump(doc, f, indent=1)


def build_suite(outdir, seed, verify, log=print):
    S = Suite(outdir, seed, verify)
    t0 = time.time()

    def note(msg):
        log('[%6.1fs] %s' % (time.time() - t0, msg))

    # -------------------------------------------------------- lossless: sizes
    note('lossless sizes')
    sizes = [(1, 1), (2, 1), (1, 2), (2, 2), (3, 3), (5, 3), (7, 1), (1, 7), (13, 11), (16, 16),
             (17, 17), (31, 33), (64, 64), (100, 37), (129, 130), (255, 3), (3, 255), (257, 9),
             (300, 200), (1000, 2)]
    for k, (w, h) in enumerate(sizes):
        rng = S.r('llsize%d' % k)
        kind = k % 4
        if kind == 0:
            px = gen_photo(w, h, rng)
        elif kind == 1:
            px = gen_smooth(w, h, rng, 'radial')
        elif kind == 2:
            px = gen_palette(w, h, rng, min(w * h, 12), alpha=True)
        else:
            px = gen_noise(w, h, rng, 4, 'few')
        S.lossless('ll_size_%dx%d' % (w, h), px, w, h, auto_opts(px))
    px = [0x80402010]
    S.lossless('ll_size_1x1_alpha', px, 1, 1, {'transforms': []})
    px = [0xff123456]
    S.lossless('ll_size_1x1_alltx', px, 1, 1, {'transforms': ['subtract_green', 'predictor', 'color'],
                                              'pred_modes': 13, 'color_mult': 'random'})

    # -------------------------------------------------------- transforms
    note('lossless transforms')
    base = gen_photo(37, 29, S.r('pred'), 'mostly')
    S.lossless('ll_tx_none', base, 37, 29, {'transforms': []})
    for m in range(14):
        S.lossless('ll_tx_pred_mode%02d' % m, base, 37, 29,
                   {'transforms': ['predictor'], 'pred_bits': 3, 'pred_modes': m},
                   notes='every block uses predictor mode %d' % m)
    img = gen_photo(67, 45, S.r('predb'), 'radial')
    for sb in range(2, 10):
        S.lossless('ll_tx_pred_cycle_b%d' % sb, img, 67, 45,
                   {'transforms': ['predictor'], 'pred_bits': sb, 'pred_modes': 'cycle', 'pred_offset': sb})
    S.lossless('ll_tx_pred_best_b3', img, 67, 45, {'transforms': ['predictor'], 'pred_bits': 3})
    S.lossless('ll_tx_pred_random_b2', img, 67, 45,
               {'transforms': ['predictor'], 'pred_bits': 2, 'pred_modes': 'random'})
    S.lossless('ll_tx_pred_junk', img, 67, 45,
               {'transforms': ['predictor'], 'pred_bits': 2, 'pred_modes': 'cycle', 'pred_junk': True},
               notes='predictor image has random alpha/red/blue; only green selects the mode')
    for w, h in ((1, 9), (9, 1), (2, 2)):
        px = gen_photo(w, h, S.r('predsmall%d' % w))
        S.lossless('ll_tx_pred_%dx%d' % (w, h), px, w, h,
                   {'transforms': ['predictor'], 'pred_bits': 2, 'pred_modes': 'cycle'})
    for sb in (2, 3, 5, 9):
        S.lossless('ll_tx_color_rand_b%d' % sb, img, 67, 45,
                   {'transforms': ['color'], 'color_bits': sb, 'color_mult': 'random', 'color_seed': sb})
    S.lossless('ll_tx_color_fit', img, 67, 45, {'transforms': ['color'], 'color_bits': 4})
    S.lossless('ll_tx_color_extreme', img, 67, 45,
               {'transforms': ['color'], 'color_bits': 2,
                'color_mult': [[-128, 127, -1], [127, -128, 1], [0, 0, 0], [-1, -1, -128], [64, -64, 127]]})
    S.lossless('ll_tx_subgreen', img, 67, 45, {'transforms': ['subtract_green']})
    pal_cases = [(1, 9, 5), (2, 13, 7), (3, 17, 3), (4, 9, 9), (5, 33, 5), (11, 7, 8), (16, 31, 4),
                 (17, 19, 6), (40, 20, 20), (200, 40, 30), (256, 64, 32)]
    for n, w, h in pal_cases:
        px = gen_palette(w, h, S.r('pal%d' % n), n, alpha=(n % 2 == 1))
        S.lossless('ll_tx_index_%dcol_%dx%d' % (n, w, h), px, w, h,
                   {'transforms': ['color_indexing'], 'palette_order': 'shuffle' if n > 8 else 'first'})
    px = gen_palette(10, 3, S.r('palpad'), 2)
    S.lossless('ll_tx_index_pad5', px, 10, 3, {'transforms': ['color_indexing'], 'palette_pad': 3},
               notes='2 colours used, palette of 5 (unused entries): 4-bit bundling')
    for n, w, h in ((1, 11, 3), (3, 13, 4), (9, 7, 5), (20, 9, 4)):
        px = gen_palette(w, h, S.r('oor%d' % n), n)
        for k in range(0, len(px), 3):
            px[k] = 0
        o = {'transforms': ['color_indexing'], 'palette_oor': True}
        S.lossless('ll_tx_index_oor_%dcol' % n, px, w, h, o,
                   notes='transparent-black pixels coded with an index >= color_table_size '
                         '(RFC 9649 3.5.4: such indices give 0x00000000)')
    # combinations
    photo = gen_photo(53, 41, S.r('combo'), 'mostly')
    combos = [['subtract_green', 'predictor', 'color'], ['color', 'predictor', 'subtract_green'],
              ['predictor', 'color'], ['predictor', 'subtract_green'], ['color', 'subtract_green'],
              ['subtract_green', 'color', 'predictor']]
    ab = {'subtract_green': 'sg', 'predictor': 'pr', 'color': 'ct', 'color_indexing': 'ci'}
    for c in combos:
        S.lossless('ll_combo_' + '_'.join(ab[t] for t in c), photo, 53, 41,
                   {'transforms': c, 'pred_bits': 3, 'color_bits': 3, 'color_mult': 'random'})
    pimg = gen_palette(45, 30, S.r('combopal'), 12)
    for c in (['color_indexing', 'predictor'], ['color_indexing', 'predictor', 'color', 'subtract_green'],
              ['subtract_green', 'color_indexing'], ['predictor', 'color_indexing'],
              ['subtract_green', 'predictor', 'color', 'color_indexing']):
        o = {'transforms': c, 'pred_bits': 2, 'pred_modes': 'cycle', 'color_bits': 2, 'color_mult': 'random'}
        if c[-1] == 'color_indexing':
            o['pred_modes'] = [1, 2]    # keeps the residuals to <= 256 distinct values
        try:
            S.lossless('ll_combo_' + '_'.join(ab[t] for t in c), pimg, 45, 30, o)
        except ValueError as e:
            note('skipped combo %s: %s' % (c, e))
    pimg2 = gen_palette(30, 20, S.r('combopal2'), 30)
    S.lossless('ll_combo_ci_pr_30col', pimg2, 30, 20,
               {'transforms': ['color_indexing', 'predictor'], 'pred_bits': 2})

    # -------------------------------------------------------- colour cache
    note('lossless colour cache')
    cimg = gen_palette(64, 48, S.r('cache'), 300 if False else 200)
    cimg = [p if (k * 7) % 5 else (0xff000000 | S.r('cn%d' % (k % 50)).getrandbits(24)) for k, p in enumerate(cimg)]
    for cb in range(0, 12):
        S.lossless('ll_cache_b%d' % cb, cimg, 64, 48,
                   {'transforms': ['subtract_green', 'predictor'], 'pred_bits': 4, 'cache_bits': cb,
                    'lz77': 'hash' if cb % 2 else 'none'})
    zimg = [0] * 40 + gen_noise(10, 6, S.r('zc'), 3)
    S.lossless('ll_cache_zero_init', zimg, 10, 10, {'transforms': [], 'cache_bits': 4, 'lz77': 'none'},
               notes='first pixel is transparent black, found in the zero-initialised cache')
    S.lossless('ll_cache_sub', img, 67, 45,
               {'transforms': ['predictor', 'color'], 'pred_bits': 2, 'pred_modes': 'random',
                'color_bits': 2, 'color_mult': 'random', 'cache_bits': 6,
                'sub': {'lz77': 'hash', 'cache_bits': 3}},
               notes='colour cache inside the predictor and colour-transform sub-images')
    pimg3 = gen_palette(40, 30, S.r('palc'), 60)
    S.lossless('ll_cache_palette_sub', pimg3, 40, 30,
               {'transforms': ['color_indexing'], 'cache_bits': 5, 'sub': {'lz77': 'none', 'cache_bits': 2}})

    # -------------------------------------------------------- LZ77
    note('lossless LZ77')
    timg = gen_tiles(96, 70, S.r('tiles'), 11, 7)
    S.lossless('ll_lz_none', timg, 96, 70, {'transforms': [], 'lz77': 'none'})
    S.lossless('ll_lz_rle', timg, 96, 70, {'transforms': [], 'lz77': 'rle'})
    S.lossless('ll_lz_hash', timg, 96, 70, {'transforms': [], 'lz77': 'hash'})
    S.lossless('ll_lz_plain', timg, 96, 70, {'transforms': [], 'lz77': 'hash', 'dist': 'plain'},
               notes='every distance coded as distance+120, never through the distance map')
    mimg = gen_mapcopy(40, 60, S.r('map'))
    S.lossless('ll_lz_map_all120', mimg, 40, 60, {'transforms': [], 'lz77': 'map'},
               notes='planted copies for all 120 distance-map codes')
    for w in (1, 2, 3, 5, 8):
        h = 60 // w + 5
        px = gen_noise(w, h, S.r('narrow%d' % w), 3)
        S.lossless('ll_lz_map_w%d' % w, px, w, h, {'transforms': [], 'lz77': 'map', 'min_match': 2},
                   notes='narrow image: distance-map offsets alias')
        S.lossless('ll_lz_clamp_w%d' % w, px, w, h, {'transforms': [], 'lz77': 'map', 'min_match': 2,
                                                     'dist': 'clamp'},
                   notes='distance 1 coded with a map entry whose xi + yi*width < 1 (clamped to 1)')
    S.lossless('ll_lz_minlen1', gen_noise(50, 30, S.r('ml1'), 2), 50, 30,
               {'transforms': [], 'lz77': 'map', 'min_match': 1})
    flat = [0xff336699] * (128 * 96)
    for k in range(0, len(flat), 997):
        flat[k] = 0xff000000 | S.r('fl%d' % k).getrandbits(24)
    S.lossless('ll_lz_maxlen', flat, 128, 96, {'transforms': [], 'lz77': 'rle'},
               notes='copies of the maximum length 4096')
    big = gen_tiles(300, 200, S.r('long'), 300, 37)
    S.lossless('ll_lz_long', big, 300, 200, {'transforms': [], 'lz77': 'hash'},
               notes='rows repeat every 37 rows: long plain distances')
    fw, fh = 1024, 769
    far = gen_far(fw, fh, S.r('far'))
    S.lossless('ll_lz_far', far, fw, fh, {'transforms': [], 'lz77': 'hash'},
               notes='copies over distances in every distance prefix range 22..39 (up to 786k pixels)')

    # -------------------------------------------------------- meta prefix codes
    note('lossless meta prefix codes')
    mp = gen_photo(80, 64, S.r('meta'), 'radial')
    for b in range(2, 10):
        S.lossless('ll_meta_b%d' % b, mp, 80, 64,
                   {'transforms': ['subtract_green', 'predictor'], 'pred_bits': 3, 'cache_bits': 4,
                    'meta': {'bits': b, 'groups': 'tiles', 'n': 4}})
    for n in (2, 16, 64, 300):
        S.lossless('ll_meta_groups%d' % n, mp, 80, 64,
                   {'transforms': ['subtract_green', 'predictor'], 'pred_bits': 3,
                    'meta': {'bits': 2, 'groups': 'index', 'n': n}},
                   notes='%d prefix-code groups%s' % (n, ' (group index > 255 uses the red channel)' if n > 256 else ''))
    S.lossless('ll_meta_gaps', mp, 80, 64,
               {'transforms': ['predictor'], 'meta': {'bits': 3, 'groups': 'tiles', 'n': 4, 'ids': [0, 3, 7, 12]}},
               notes='groups 1,2,4-6,8-11 are never referenced but present')
    S.lossless('ll_meta_junk', mp, 80, 64,
               {'transforms': ['predictor'], 'meta': {'bits': 4, 'groups': 'random', 'n': 5, 'junk': True}},
               notes='entropy image alpha/blue channels are random (ignored)')
    S.lossless('ll_meta_content', mp, 80, 64,
               {'transforms': ['subtract_green', 'predictor', 'color'], 'meta': {'bits': 4, 'groups': 'content', 'n': 6},
                'cache_bits': 7})
    S.lossless('ll_meta_mixedcodes', mp, 80, 64,
               {'transforms': ['predictor'], 'meta': {'bits': 3, 'groups': 'tiles', 'n': 5},
                'group_codes': [{}, {'simple': False}, {'rle': 'none'}, {'rle': 'full', 'max_symbol': True},
                                {'first8': True, 'swap2': True}]},
               notes='different code-length coding styles per group')
    S.lossless('ll_meta_sub_lz', mp, 80, 64,
               {'transforms': ['predictor'], 'pred_bits': 2, 'meta': {'bits': 2, 'groups': 'stripes', 'n': 3},
                'sub': {'lz77': 'map', 'cache_bits': 4}})

    # -------------------------------------------------------- prefix codes
    note('lossless prefix-code representations')
    one = [0xff000100] * 24
    S.lossless('ll_codes_simple1_1bit', one, 6, 4, {'transforms': [], 'lz77': 'none'},
               notes='single-symbol simple codes, symbols 0/1 in the 1-bit form, alpha 255 in 8 bits')
    S.lossless('ll_codes_simple1_8bit', one, 6, 4, {'transforms': [], 'lz77': 'none', 'codes': {'first8': True}})
    two = [0xff102030 if (k * 5) % 3 else 0x7f405060 for k in range(35)]
    S.lossless('ll_codes_simple2', two, 7, 5, {'transforms': [], 'lz77': 'none'})
    S.lossless('ll_codes_simple2_swapped', two, 7, 5, {'transforms': [], 'lz77': 'none',
                                                         'codes': {'swap2': True}},
               notes='two-symbol simple codes with the larger symbol first')
    twob = [0xff000001 if k % 3 else 0xff010000 for k in range(35)]
    S.lossless('ll_codes_simple2_1bit', twob, 7, 5, {'transforms': [], 'lz77': 'none'})
    S.lossless('ll_codes_normal_only', img, 67, 45,
               {'transforms': ['predictor'], 'pred_bits': 3, 'codes': {'simple': False},
                'sub': {'lz77': 'rle', 'codes': {'simple': False}}},
               notes='no simple codes: one-symbol codes as a single leaf in a normal code')
    S.lossless('ll_codes_rle_none', img, 67, 45, {'transforms': ['predictor'], 'codes': {'rle': 'none'}})
    S.lossless('ll_codes_rle_full', img, 67, 45, {'transforms': ['predictor'], 'codes': {'rle': 'full'},
                                                  'sub': {'lz77': 'rle', 'codes': {'rle': 'full'}}},
               notes='code 16 used right after zero runs and before any non-zero length (repeats 8)')
    S.lossless('ll_codes_maxsym', img, 67, 45, {'transforms': ['predictor'], 'codes': {'max_symbol': True}})
    S.lossless('ll_codes_maxsym_k7', img, 67, 45,
               {'transforms': ['predictor'], 'codes': {'max_symbol': True, 'max_symbol_k': 7}},
               notes='max_symbol with length_nbits = 16')
    S.lossless('ll_codes_maxsym_full', img, 67, 45,
               {'transforms': ['predictor'], 'codes': {'max_symbol': True, 'rle': 'full'}},
               notes='max_symbol counts code-length symbols read, including repeat codes')
    flatgreen = [0xff000000 | (k % 256) << 8 for k in range(256 * 4)]
    S.lossless('ll_codes_cl_single', flatgreen, 64, 16,
               {'transforms': [], 'lz77': 'none', 'codes': {'cl_single': True, 'rle': 'none', 'max_symbol': True}},
               notes='uniform 256-symbol code: the code-length code has a single symbol (zero bits)')
    S.lossless('ll_codes_cl_single16', flatgreen, 64, 16,
               {'transforms': [], 'lz77': 'none', 'codes': {'cl_single': True, 'rle': 'full', 'max_symbol': True}},
               notes='code lengths all 8 coded with code 16 only (initial previous length 8)')
    deep = []
    rng = S.r('deep')
    for k in range(4000):
        v = 0
        while v < 40 and rng.random() < 0.62:
            v += 1
        deep.append(0xff000000 | (v << 8) | ((v * 3) & 255))
    S.lossless('ll_codes_deep', deep, 80, 50, {'transforms': [], 'lz77': 'none'},
               notes='skewed statistics give long codes')
    fib = [1, 1]
    while len(fib) < 18:
        fib.append(fib[-1] + fib[-2])
    for nsym, w, h, nm, txt in ((16, 63, 41, 'll_codes_len15', 'Fibonacci symbol counts: 15-bit codes'),
                                (18, 76, 89, 'll_codes_len_limited',
                                 'Fibonacci counts with Huffman depth 17: the encoder length-limits the code')):
        vals = [s for s in range(nsym) for _ in range(fib[s])]
        S.r('fib%d' % nsym).shuffle(vals)
        S.lossless(nm, [0xff000000 | (s << 8) for s in vals], w, h, {'transforms': [], 'lz77': 'none'}, notes=txt)

    # -------------------------------------------------------- alpha
    note('lossless alpha')
    op = gen_photo(33, 21, S.r('aop'))
    S.lossless('ll_alpha_opaque_hint0', op, 33, 21, auto_opts(op, {'alpha_hint': 0}))
    S.lossless('ll_alpha_opaque_hint1', op, 33, 21, auto_opts(op, {'alpha_hint': 1}))
    va = gen_photo(33, 21, S.r('ava'), 'radial')
    S.lossless('ll_alpha_varied_hint1', va, 33, 21, auto_opts(va, {'alpha_hint': 1}))
    S.lossless('ll_alpha_varied_hint0', va, 33, 21, auto_opts(va, {'alpha_hint': 0}),
               notes='alpha_is_used = 0 although alpha varies; the hint must not change decoding '
                     '(Windows WIC nevertheless outputs it opaque)',
               extra_case={'hint_mismatch': True})
    S.lossless('ll_alpha_binary', gen_smooth(40, 24, S.r('abin'), 'binary'), 40, 24,
               {'transforms': ['subtract_green', 'predictor'], 'pred_bits': 3})
    S.lossless('ll_alpha_noise', gen_noise(30, 30, S.r('anoise'), 256, 'noise'), 30, 30,
               {'transforms': ['predictor'], 'pred_bits': 2})
    z = gen_photo(24, 16, S.r('azero'), 'binary')
    S.lossless('ll_alpha_zero_rgb', z, 24, 16, {'transforms': ['predictor'], 'pred_bits': 2},
               notes='fully transparent pixels keep non-zero RGB (VP8L stores them exactly)',
               extra_case={'transparent_rgb_significant': True})
    allz = [0x00000000] * 50
    S.lossless('ll_alpha_all_transparent', allz, 10, 5, {'transforms': []})

    # -------------------------------------------------------- extended lossless
    note('extended container, lossless')
    ex = gen_photo(29, 19, S.r('ext'), 'radial')
    exo = auto_opts(ex)
    S.lossless('x_ll_vp8x', ex, 29, 19, exo, container='extended')
    S.lossless('x_ll_iccp', ex, 29, 19, exo, container='extended', meta={'icc': True})
    S.lossless('x_ll_exif', ex, 29, 19, exo, container='extended', meta={'exif': True})
    S.lossless('x_ll_xmp', ex, 29, 19, exo, container='extended', meta={'xmp': True})
    S.lossless('x_ll_unknown', ex, 29, 19, exo, container='extended',
               meta={'unknown': [(b'XYZW', b'unknown chunk, odd size')]})
    S.lossless('x_ll_all_meta', ex, 29, 19, exo, container='extended',
               meta={'icc': True, 'exif': True, 'xmp': True,
                     'unknown': [(b'ABCD', b'\x01\x02\x03'), (b'abcd', b'')]})
    S.lossless('x_ll_exif_early', ex, 29, 19, exo, container='extended', meta={'exif': True, 'early_exif': True},
               notes='EXIF chunk placed before the image chunk (metadata MAY appear out of order)')
    S.lossless('x_ll_trailing', ex, 29, 19, exo, container='extended', meta={'trailing': b'junk after RIFF'},
               notes='bytes after the RIFF payload (readers MAY ignore them)')
    opq = gen_photo(29, 19, S.r('ext2'))
    S.lossless('x_ll_vp8x_opaque', opq, 29, 19, auto_opts(opq), container='extended')
    S.lossless('x_ll_alpha_flag_off', ex, 29, 19, exo, container='extended', meta={'alpha_flag': False},
               notes='VP8X alpha flag clear although the VP8L image has alpha; .rgba keeps the alpha '
                     '(Windows WIC outputs it opaque)',
               extra_case={'hint_mismatch': True})

    # -------------------------------------------------------- random lossless
    note('random lossless configurations')
    tr_all = ['subtract_green', 'predictor', 'color', 'color_indexing']
    for k in range(60):
        rng = S.r('rand%d' % k)
        w = rng.choice([1, 2, 3, 5, 8, 13, 16, 21, 32, 47, 64, 77])
        h = rng.choice([1, 2, 4, 7, 9, 16, 23, 31, 40])
        content = rng.choice(['photo', 'smooth', 'palette', 'noise', 'tiles'])
        am = rng.choice(['opaque', 'opaque', 'radial', 'binary', 'few', 'noise'])
        if content == 'photo':
            px = gen_photo(w, h, rng, am)
        elif content == 'smooth':
            px = gen_smooth(w, h, rng, am)
        elif content == 'palette':
            px = gen_palette(w, h, rng, rng.randint(1, min(64, w * h)), alpha=rng.random() < 0.5)
        elif content == 'noise':
            px = gen_noise(w, h, rng, rng.choice([2, 3, 16, 256]), am)
        else:
            px = gen_tiles(w, h, rng, rng.randint(1, 9), rng.randint(1, 5), am)
        trs = [t for t in tr_all if rng.random() < 0.5]
        rng.shuffle(trs)
        o = {'transforms': trs, 'pred_bits': rng.randint(2, 6),
             'pred_modes': rng.choice(['best', 'cycle', 'random']), 'pred_offset': rng.randrange(14),
             'color_bits': rng.randint(2, 6), 'color_mult': rng.choice(['fit', 'random']),
             'color_seed': k, 'pred_seed': k,
             'cache_bits': rng.choice([0, 0, 1, 3, 5, 8, 10, 11]),
             'lz77': rng.choice(['none', 'rle', 'hash', 'map']),
             'dist': rng.choice(['map', 'map', 'plain', 'clamp']),
             'min_match': rng.choice([1, 2, 3, 4]),
             'codes': rng.choice([{}, {'simple': False}, {'rle': 'none'}, {'rle': 'full'},
                                  {'max_symbol': True}, {'first8': True, 'swap2': True},
                                  {'max_symbol': True, 'rle': 'full', 'cl_single': True}]),
             'sub': {'lz77': rng.choice(['none', 'rle', 'hash']), 'cache_bits': rng.choice([0, 0, 2, 4]),
                     'codes': rng.choice([{}, {'simple': False}, {'rle': 'full'}])}}
        if rng.random() < 0.4:
            o['meta'] = {'bits': rng.randint(2, 5), 'groups': rng.choice(['tiles', 'random', 'index']),
                         'n': rng.randint(1, 9), 'seed': k}
        if rng.random() < 0.3:
            # forced hint: always 1 with alpha present, either value when opaque
            o['alpha_hint'] = 1 if any((q >> 24) != 255 for q in px) else rng.randint(0, 1)
        try:
            S.lossless('ll_rand_%03d' % k, px, w, h, o, notes='random configuration %d' % k)
        except ValueError:
            o['transforms'] = [t for t in o['transforms'] if t != 'color_indexing']
            S.lossless('ll_rand_%03d' % k, px, w, h, o, notes='random configuration %d' % k)

    # -------------------------------------------------------- lossy
    note('lossy')
    for w, h in ((1, 1), (2, 2), (3, 5), (15, 15), (16, 16), (17, 17), (31, 33), (47, 16), (16, 47),
                 (64, 64), (100, 75), (130, 66)):
        S.lossy('ly_size_%dx%d' % (w, h), gen_shapes(w, h, S.r('lys%dx%d' % (w, h))), w, h, {'q': 30})
    qsrc = gen_photo(96, 80, S.r('lyq'))
    for q in (0, 5, 15, 30, 50, 70, 90, 110, 127):
        S.lossy('ly_q%03d' % q, qsrc, 96, 80, {'q': q})
    qsrc2 = gen_shapes(96, 80, S.r('lyq2'))
    for q in (0, 60, 127):
        S.lossy('ly_q%03d_shapes' % q, qsrc2, 96, 80, {'q': q})
    msrc = gen_shapes(80, 64, S.r('lym'))
    for pol in ('dc', 'i16', 'bpred', 'cycle', 'random', 'best'):
        S.lossy('ly_modes_%s' % pol, msrc, 80, 64, {'q': 25, 'modes': pol, 'bmodes': 'best' if pol != 'random' else 'random',
                                                    'seed': 3})
    S.lossy('ly_modes_cycle_q90', msrc, 80, 64, {'q': 90, 'modes': 'cycle', 'cycle_offset': 2})
    msmall = [msrc[y * 80 + x] for y in range(32) for x in range(48)]
    for m in range(10):
        S.lossy('ly_bmode_%s' % BMODE_NAMES[m].lower(), msmall, 48, 32,
                {'q': 20, 'modes': 'bpred', 'bmodes': m}, notes='every subblock uses %s' % BMODE_NAMES[m])
    for m in range(4):
        S.lossy('ly_ymode_%s' % YMODE_NAMES[m].lower(), msmall, 48, 32,
                {'q': 20, 'modes': m, 'uvmodes': 'cycle'})
    flat = [0xff7090b0] * (64 * 48)
    for y in range(20, 30):
        for x in range(30, 40):
            flat[y * 64 + x] = 0xffd02010
    S.lossy('ly_skip_on', flat, 64, 48, {'q': 40, 'skip': True})
    S.lossy('ly_skip_off', flat, 64, 48, {'q': 40, 'skip': False})
    tall = gen_shapes(64, 150, S.r('parts'))
    for lp in range(4):
        S.lossy('ly_parts%d' % (1 << lp), tall, 64, 150, {'q': 35, 'log2_parts': lp})
    lfsrc = gen_shapes(64, 64, S.r('lf'))
    for ft, lvl, sh in ((0, 20, 0), (0, 63, 7), (1, 30, 0), (1, 10, 4), (0, 40, 3)):
        S.lossy('ly_lf_%s_l%d_s%d' % ('simple' if ft else 'normal', lvl, sh), lfsrc, 64, 64,
                {'q': 60, 'filter_type': ft, 'filter_level': lvl, 'sharpness': sh},
                notes='loop filter on: no .yuv sidecar (encoder does not model the filter)')
    S.lossy('ly_lf_deltas', lfsrc, 64, 64, {'q': 60, 'filter_level': 25, 'lf_deltas': [[5, -3, 2, -8], [-4, 6, 0, 9]],
                                             'modes': 'cycle'})
    S.lossy('ly_qdeltas_pos', msrc, 80, 64, {'q': 40, 'deltas': {'ydc': 5, 'y2dc': 7, 'y2ac': 9, 'uvdc': 3, 'uvac': 15}})
    S.lossy('ly_qdeltas_neg', msrc, 80, 64, {'q': 40, 'deltas': {'ydc': -15, 'y2dc': -4, 'y2ac': -9, 'uvdc': -6, 'uvac': -2}})
    S.lossy('ly_qdeltas_clamp', msrc, 80, 64, {'q': 120, 'deltas': {'ydc': 15, 'y2dc': 15, 'y2ac': 15, 'uvdc': 15, 'uvac': 15}},
            notes='indices clamp to 127; chroma DC factor clamps to 132')
    S.lossy('ly_qdeltas_low', msrc, 80, 64, {'q': 2, 'deltas': {'y2ac': -5, 'ydc': -3}},
            notes='Y2 AC factor at its minimum of 8')
    S.lossy('ly_segments_abs', msrc, 80, 64, {'q': 40, 'segments': {'q': [10, 40, 80, 127], 'lf': [0, 0, 0, 0], 'abs': True}})
    S.lossy('ly_segments_delta', msrc, 80, 64, {'q': 50, 'segments': {'q': [-20, 0, 15, -50], 'abs': False, 'map': 'random'}})
    S.lossy('ly_segments_lf', msrc, 80, 64, {'q': 50, 'filter_level': 20,
                                             'segments': {'q': [30, 50, 70, 90], 'lf': [10, -20, 33, 0], 'abs': True,
                                                          'probs': [128, 255, 60]}})
    for pu in ('auto', 'random', 'all'):
        S.lossy('ly_probupd_%s' % pu, msrc, 80, 64, {'q': 30, 'prob_update': pu})
    S.lossy('ly_scale_bits', msrc, 80, 64, {'q': 30, 'hscale': 1, 'vscale': 3},
            notes='frame header scaling bits set (upscaling hint only; decode at coded size)',
            )
    S.lossy('ly_noise_q0', gen_noise(48, 48, S.r('lyn')), 48, 48, {'q': 0},
            notes='full-range noise at q 0: large coefficients (DCT_cat6)')
    S.lossy('ly_version1', msrc, 80, 64, {'q': 30, 'version': 1, 'filter_type': 1, 'filter_level': 0},
            notes='frame tag version 1 (bilinear/simple profile); key frame decodes the same')
    S.lossy('ly_refresh_entropy', msrc, 80, 64, {'q': 30, 'refresh_entropy': 1})
    S.lossy('x_ly_vp8x', msrc, 80, 64, {'q': 30}, container='extended')
    S.lossy('x_ly_all_meta', msrc, 80, 64, {'q': 30}, container='extended',
            meta={'icc': True, 'exif': True, 'xmp': True, 'unknown': [(b'XYZW', b'xyzw')]})
    for k in range(20):
        rng = S.r('lyrand%d' % k)
        w, h = rng.randint(1, 90), rng.randint(1, 90)
        p = {'q': rng.randint(0, 127), 'modes': rng.choice(['best', 'cycle', 'random', 'i16', 'bpred']),
             'bmodes': rng.choice(['best', 'random']), 'skip': rng.random() < 0.7,
             'log2_parts': rng.randint(0, 3), 'seed': k,
             'prob_update': rng.choice(['none', 'auto', 'random']),
             'deltas': {key: rng.randint(-15, 15) for key in ('ydc', 'y2dc', 'y2ac', 'uvdc', 'uvac')
                        if rng.random() < 0.3}}
        if rng.random() < 0.3:
            p['segments'] = {'q': [rng.randint(0, 127) for _ in range(4)], 'abs': True, 'map': 'random'}
        S.lossy('ly_rand_%02d' % k, gen_shapes(w, h, rng), w, h, p, notes='random configuration %d' % k)

    # -------------------------------------------------------- lossy + alpha
    note('lossy + ALPH')
    asrc = gen_shapes(57, 41, S.r('alph'), 'radial')
    for comp in (0, 1):
        for filt in range(4):
            S.lossy('la_c%d_f%d' % (comp, filt), asrc, 57, 41, {'q': 30},
                    alpha={'comp': comp, 'filt': filt, 'pre': 0,
                           'vo': {'transforms': ['predictor'], 'pred_bits': 3}})
    lev = [(p & 0x00ffffff) | ((((p >> 24) // 64) * 85) << 24) for p in asrc]
    S.lossy('la_pre1_raw', lev, 57, 41, {'q': 30}, alpha={'comp': 0, 'filt': 1, 'pre': 1})
    S.lossy('la_pre1_vp8l', lev, 57, 41, {'q': 30},
            alpha={'comp': 1, 'filt': 0, 'pre': 1, 'vo': {'transforms': ['color_indexing']}},
            notes='level-reduced alpha (4 levels), pre-processing bits = 1')
    for w, h in ((1, 1), (3, 3), (17, 5), (33, 31)):
        S.lossy('la_size_%dx%d' % (w, h), gen_shapes(w, h, S.r('las%d' % w), 'noise'), w, h, {'q': 30},
                alpha={'comp': 1, 'filt': 3, 'vo': {'transforms': ['predictor'], 'pred_bits': 2}})
    bina = gen_shapes(50, 30, S.r('labin'), 'binary')
    S.lossy('la_vp8l_palette', bina, 50, 30, {'q': 30},
            alpha={'comp': 1, 'filt': 0, 'vo': {'transforms': ['color_indexing']}},
            notes='binary alpha via colour indexing with 8 pixels per byte')
    S.lossy('la_vp8l_cache', asrc, 57, 41, {'q': 30},
            alpha={'comp': 1, 'filt': 2, 'vo': {'transforms': [], 'cache_bits': 6, 'lz77': 'map'}})
    S.lossy('la_vp8l_meta', asrc, 57, 41, {'q': 30},
            alpha={'comp': 1, 'filt': 1, 'vo': {'transforms': ['predictor'],
                                                'meta': {'bits': 3, 'groups': 'tiles', 'n': 3}}})
    S.lossy('la_vp8l_junk', asrc, 57, 41, {'q': 30},
            alpha={'comp': 1, 'filt': 0, 'vo': {'transforms': ['subtract_green', 'predictor', 'color'],
                                                'alpha_junk': True, 'color_mult': 'random'}},
            notes='lossless alpha stream with random A/R/B channels: only green is the alpha')
    S.lossy('la_all_transparent', [0x00204060] * (20 * 12), 20, 12, {'q': 30},
            alpha={'comp': 1, 'filt': 0, 'vo': {'transforms': []}})
    S.lossy('la_all_opaque', gen_shapes(20, 12, S.r('laop')), 20, 12, {'q': 30},
            alpha={'comp': 0, 'filt': 3})
    S.lossy('la_all_meta', asrc, 57, 41, {'q': 30}, alpha={'comp': 1, 'filt': 3, 'vo': {'transforms': ['predictor']}},
            meta={'icc': True, 'exif': True, 'xmp': True, 'unknown': [(b'QQQQ', b'?')]})

    # -------------------------------------------------------- animation
    note('animation')

    def frame(rng, w, h, alpha='opaque', kind='photo'):
        if kind == 'palette':
            px = gen_palette(w, h, rng, 6, alpha=alpha != 'opaque')
            return [p | 0xff000000 if (p >> 24) >= 128 else 0 for p in px]
        return zero_transparent((gen_photo if kind == 'photo' else gen_smooth)(w, h, rng, alpha))

    rng = S.r('an1')
    fr = [{'x': 0, 'y': 0, 'w': 40, 'h': 30, 'dur': 100, 'blend': False, 'dispose': False,
           'px': frame(rng, 40, 30)} for _ in range(3)]
    S.animation('an_ll_basic', 40, 30, fr)
    rng = S.r('an2')
    fr = [{'x': 0, 'y': 0, 'w': 64, 'h': 48, 'dur': 80, 'blend': False, 'dispose': False,
           'px': frame(rng, 64, 48, 'opaque', 'smooth')}]
    for k, (x, y, w, h) in enumerate(((2, 4, 17, 9), (10, 0, 33, 21), (40, 30, 24, 18), (0, 46, 1, 2),
                                      (62, 0, 2, 48), (20, 20, 7, 7))):
        fr.append({'x': x, 'y': y, 'w': w, 'h': h, 'dur': 50 + k, 'blend': k % 2 == 0, 'dispose': False,
                   'px': frame(rng, w, h, 'binary' if k % 2 == 0 else 'opaque')})
    S.animation('an_ll_offsets', 64, 48, fr, notes='sub-rectangles at even offsets, odd sizes, edges')
    rng = S.r('an3')
    fr = []
    for k in range(5):
        x, y = (k * 6) % 20, (k * 4) % 14
        fr.append({'x': x, 'y': y, 'w': 21, 'h': 15, 'dur': 60, 'blend': k % 2 == 1, 'dispose': k % 2 == 0,
                   'px': frame(rng, 21, 15, 'binary' if k % 3 else 'opaque')})
    S.animation('an_ll_dispose', 44, 32, fr, notes='alternating dispose-to-background and blending')
    rng = S.r('an4')
    fr = [{'x': 0, 'y': 0, 'w': 48, 'h': 32, 'dur': 100, 'blend': False, 'dispose': False,
           'px': frame(rng, 48, 32, 'binary', 'smooth')}]
    holes = frame(rng, 48, 32, 'radial', 'smooth')
    # semi-transparent pixels only where the canvas is transparent; opaque or clear elsewhere
    base_a = [q >> 24 for q in fr[0]['px']]
    blended = []
    for k, q in enumerate(holes):
        if base_a[k] == 0:
            blended.append(q)
        else:
            blended.append(q | 0xff000000 if (q >> 24) > 128 else 0)
    fr.append({'x': 0, 'y': 0, 'w': 48, 'h': 32, 'dur': 100, 'blend': True, 'dispose': False, 'px': blended})
    fr.append({'x': 8, 'y': 6, 'w': 21, 'h': 13, 'dur': 100, 'blend': False, 'dispose': False,
               'px': frame(rng, 21, 13, 'binary')})
    S.animation('an_ll_blend_exact', 48, 32, fr,
                notes='alpha blending where the result is exact (source alpha 0/255, or destination alpha 0)')
    rng = S.r('an5')
    fr = [{'x': 0, 'y': 0, 'w': 30, 'h': 20, 'dur': d, 'blend': False, 'dispose': False,
           'px': frame(rng, 30, 20, 'opaque', 'palette')} for d in (0, 1, 2, 10, 11, 65535, 16777215)]
    S.animation('an_durations', 30, 20, fr, notes='durations 0, 1, 2, 10, 11, 65535 and 16777215 (24-bit max)')
    for loops in (0, 1, 65535):
        rng = S.r('anl%d' % loops)
        fr = [{'x': 0, 'y': 0, 'w': 16, 'h': 16, 'dur': 200, 'blend': False, 'dispose': False,
               'px': frame(rng, 16, 16)} for _ in range(2)]
        S.animation('an_loops%d' % loops, 16, 16, fr, loops=loops)
    rng = S.r('anbg')
    fr = [{'x': 4, 'y': 4, 'w': 20, 'h': 12, 'dur': 100, 'blend': True, 'dispose': True,
           'px': frame(rng, 20, 12, 'binary')} for _ in range(3)]
    S.animation('an_bgcolor', 32, 24, fr, bg=(0x30, 0x60, 0x90, 0xff),
                notes='opaque ANIM background colour; .frames composes with transparent black')
    rng = S.r('ansingle')
    S.animation('an_single', 25, 17, [{'x': 0, 'y': 0, 'w': 25, 'h': 17, 'dur': 0, 'blend': True,
                                       'dispose': False, 'px': frame(rng, 25, 17, 'radial')}],
                notes='animation flag with one frame')
    rng = S.r('anmany')
    fr = []
    for k in range(30):
        x, y = 2 * rng.randint(0, 10), 2 * rng.randint(0, 8)
        w, h = rng.randint(1, 40 - x), rng.randint(1, 30 - y)
        fr.append({'x': x, 'y': y, 'w': w, 'h': h, 'dur': rng.choice([0, 1, 20, 40]),
                   'blend': rng.random() < 0.5, 'dispose': rng.random() < 0.3,
                   'px': frame(rng, w, h, rng.choice(['opaque', 'binary']), rng.choice(['photo', 'palette']))})
    S.animation('an_many', 40, 30, fr, notes='30 random frames')
    rng = S.r('anlossy')
    fr = [{'x': 0, 'y': 0, 'w': 48, 'h': 32, 'dur': 100, 'blend': False, 'dispose': False, 'codec': 'lossy',
           'vp8': {'q': 20}, 'px': frame(rng, 48, 32)},
          {'x': 6, 'y': 4, 'w': 25, 'h': 17, 'dur': 100, 'blend': True, 'dispose': True, 'codec': 'lossy',
           'vp8': {'q': 60}, 'px': frame(rng, 25, 17)},
          {'x': 20, 'y': 10, 'w': 28, 'h': 22, 'dur': 100, 'blend': True, 'dispose': False, 'codec': 'lossy',
           'vp8': {'q': 40, 'modes': 'bpred'}, 'px': frame(rng, 28, 22)}]
    S.animation('an_lossy', 48, 32, fr, notes='lossy frames: RGB approximate (see .fmask)')
    rng = S.r('anla')
    fr = [{'x': 0, 'y': 0, 'w': 48, 'h': 32, 'dur': 100, 'blend': False, 'dispose': False, 'codec': 'lossless',
           'px': frame(rng, 48, 32)},
          {'x': 4, 'y': 2, 'w': 33, 'h': 23, 'dur': 100, 'blend': True, 'dispose': False, 'codec': 'lossy_alpha',
           'vp8': {'q': 30}, 'alph': {'comp': 1, 'filt': 1}, 'px': frame(rng, 33, 23, 'binary')},
          {'x': 10, 'y': 8, 'w': 21, 'h': 19, 'dur': 100, 'blend': False, 'dispose': True, 'codec': 'lossy_alpha',
           'vp8': {'q': 50}, 'alph': {'comp': 0, 'filt': 2}, 'px': frame(rng, 21, 19, 'binary')},
          {'x': 30, 'y': 0, 'w': 18, 'h': 32, 'dur': 100, 'blend': True, 'dispose': False, 'codec': 'lossless',
           'px': frame(rng, 18, 32, 'binary', 'palette')}]
    S.animation('an_mixed', 48, 32, fr, notes='lossless, lossy+ALPH (raw and VP8L alpha) frames')
    rng = S.r('anunk')
    fr = [{'x': 0, 'y': 0, 'w': 20, 'h': 20, 'dur': 50, 'blend': False, 'dispose': False, 'unknown': True,
           'px': frame(rng, 20, 20)},
          {'x': 2, 'y': 2, 'w': 9, 'h': 9, 'dur': 50, 'blend': True, 'dispose': False, 'unknown': True,
           'codec': 'lossy', 'px': frame(rng, 9, 9)}]
    S.animation('an_unknown_in_anmf', 20, 20, fr, meta={'unknown': [(b'ZZZZ', b'file-level')]},
                notes='unknown chunks at the end of ANMF frame data and of the file')
    rng = S.r('anedge')
    fr = [{'x': 0, 'y': 0, 'w': 33, 'h': 21, 'dur': 30, 'blend': False, 'dispose': False,
           'px': frame(rng, 33, 21)},
          {'x': 32, 'y': 20, 'w': 1, 'h': 1, 'dur': 30, 'blend': False, 'dispose': False, 'px': [0xffff0000]},
          {'x': 0, 'y': 20, 'w': 1, 'h': 1, 'dur': 30, 'blend': False, 'dispose': True, 'px': [0xff00ff00]},
          {'x': 32, 'y': 0, 'w': 1, 'h': 21, 'dur': 30, 'blend': True, 'dispose': False,
           'px': frame(rng, 1, 21, 'binary')}]
    S.animation('an_edges', 33, 21, fr, notes='1-pixel frames at the canvas edges (odd canvas size)')
    rng = S.r('anpartial')
    fr = [{'x': 0, 'y': 0, 'w': 24, 'h': 16, 'dur': 100, 'blend': False, 'dispose': False,
           'px': frame(rng, 24, 16, 'opaque')},
          {'x': 0, 'y': 0, 'w': 24, 'h': 16, 'dur': 100, 'blend': True, 'dispose': False,
           'px': frame(rng, 24, 16, 'ramp')}]
    S.animation('an_blend_partial', 24, 16, fr,
                notes='semi-transparent over opaque: blending rounding is implementation-defined (fmask 2)')
    rng = S.r('anmeta')
    fr = [{'x': 0, 'y': 0, 'w': 26, 'h': 18, 'dur': 70, 'blend': k > 0, 'dispose': False,
           'px': frame(rng, 26, 18, 'binary' if k else 'opaque')} for k in range(3)]
    S.animation('an_all_meta', 26, 18, fr, loops=3, meta={'icc': True, 'exif': True, 'xmp': True})
    rng = S.r('annoalpha')
    fr = [{'x': 0, 'y': 0, 'w': 30, 'h': 20, 'dur': 100, 'blend': True, 'dispose': False, 'codec': 'lossy',
           'px': frame(rng, 30, 20)},
          {'x': 4, 'y': 4, 'w': 10, 'h': 10, 'dur': 100, 'blend': True, 'dispose': False, 'codec': 'lossless',
           'px': frame(rng, 10, 10)}]
    S.animation('an_opaque_alphaflag0', 30, 20, fr, meta={'alpha_flag': False},
                notes='opaque frames, VP8X alpha flag clear')

    S.save()
    note('done: %d files' % len(S.cases))
    return S


# ===========================================================================
# self test

def selftest():
    rng = random.Random(1)
    # prefix value coding
    for v in list(range(1, 5000)) + [786432, 1048576]:
        pc, eb, ev = prefix_encode(v)
        if pc < 4:
            back = pc + 1
            assert eb == 0
        else:
            e = (pc - 2) >> 1
            assert e == eb and ev < (1 << eb)
            back = ((2 + (pc & 1)) << e) + ev + 1
        assert back == v, v
    # VP8L round trips
    for k in range(40):
        w, h = rng.randint(1, 40), rng.randint(1, 30)
        px = gen_photo(w, h, rng, rng.choice(['opaque', 'radial', 'binary']))
        o = {'transforms': rng.sample(['subtract_green', 'predictor', 'color'], rng.randint(0, 3)),
             'pred_bits': rng.randint(2, 5), 'pred_modes': rng.choice(['best', 'cycle', 'random']),
             'color_mult': 'random', 'cache_bits': rng.choice([0, 3, 7]),
             'lz77': rng.choice(['none', 'rle', 'hash', 'map']), 'codes': rng.choice([{}, {'simple': False}, {'rle': 'full'}]),
             'meta': {'bits': 2, 'n': 3} if k % 3 == 0 else None}
        bs = vp8l_encode(px, w, h, o, {})
        assert vp8l_decode(bs) == (w, h, px), k
    # bool coder sanity: encode random bits, decode with RFC 7.3 decoder
    be = BoolEncoder()
    bits = [(rng.randint(1, 255), rng.randint(0, 1)) for _ in range(5000)]
    for pr, b in bits:
        be.put(pr, b)
    data = be.flush()
    val = (data[0] << 8) | data[1]
    pos = 2
    rnge = 255
    cnt = 0
    for pr, b in bits:
        split = 1 + (((rnge - 1) * pr) >> 8)
        SPLIT = split << 8
        if val >= SPLIT:
            r = 1
            rnge -= split
            val -= SPLIT
        else:
            r = 0
            rnge = split
        while rnge < 128:
            val <<= 1
            rnge <<= 1
            cnt += 1
            if cnt == 8:
                cnt = 0
                val |= data[pos] if pos < len(data) else 0
                pos += 1
        assert r == b
    # transforms
    for _ in range(50):
        x = [rng.randint(-300, 300) for _ in range(16)]
        X = fdct(x)
        r = idct([int(round(v)) for v in X])
        assert max(abs(a - b) for a, b in zip(r, x)) <= 2, (x, r)
    for _ in range(50):
        dc = [rng.randint(-2000, 2000) for _ in range(16)]
        W = fwht(dc)
        r = iwht([int(round(v)) for v in W])
        assert max(abs(a - b) for a, b in zip(r, dc)) <= 1
    for _ in range(5):
        w, h = rng.randint(1, 40), rng.randint(1, 40)
        frame, _ = vp8_encode(gen_shapes(w, h, rng), w, h, {'q': rng.randint(0, 127), 'modes': 'cycle'})
        assert frame[3:6] == b'\x9d\x01\x2a'
    print('selftest ok')


# ===========================================================================
# Windows check (WIC WebP codec through WPF)

PS_DECODE = r'''
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName PresentationCore
Add-Type -AssemblyName WindowsBase
$list = [IO.File]::ReadAllLines('__LIST__')
$out = '__OUT__'
$res = New-Object System.Collections.ArrayList
foreach ($f in $list) {
  $name = [IO.Path]::GetFileNameWithoutExtension($f)
  $e = [ordered]@{ file = $name }
  try {
    $dec = [System.Windows.Media.Imaging.BitmapDecoder]::Create([Uri]$f,
      [System.Windows.Media.Imaging.BitmapCreateOptions]::IgnoreColorProfile,
      [System.Windows.Media.Imaging.BitmapCacheOption]::OnLoad)
    $e.codec = $dec.CodecInfo.FriendlyName
    try { $lc = $dec.Metadata.GetQuery('/ANIM/LoopCount'); if ($lc -ne $null) { $e.loop_count = [int]$lc } } catch {}
    $frs = New-Object System.Collections.ArrayList
    for ($i = 0; $i -lt $dec.Frames.Count; $i++) {
      $fr = $dec.Frames[$i]
      $cv = New-Object System.Windows.Media.Imaging.FormatConvertedBitmap
      $cv.BeginInit()
      $cv.Source = $fr
      $cv.DestinationFormat = [System.Windows.Media.PixelFormats]::Bgra32
      $cv.EndInit()
      $w = $cv.PixelWidth; $h = $cv.PixelHeight; $stride = $w * 4
      $buf = New-Object byte[] ($stride * $h)
      $cv.CopyPixels($buf, $stride, 0)
      [IO.File]::WriteAllBytes((Join-Path $out ('{0}.f{1}.bgra' -f $name, $i)), $buf)
      $fi = [ordered]@{ w = $w; h = $h; fmt = $fr.Format.ToString() }
      try {
        $md = $fr.Metadata
        if ($md -ne $null) {
          $v = $md.GetQuery('/ANMF/FrameDuration')
          if ($v -ne $null) { $fi.duration = [int]$v }
        }
      } catch {}
      [void]$frs.Add($fi)
    }
    $e.frames = $frs
    $e.ok = $true
  } catch {
    $e.ok = $false
    $e.error = $_.Exception.Message
  }
  [void]$res.Add($e)
}
[IO.File]::WriteAllText((Join-Path $out 'wic.json'), (ConvertTo-Json -InputObject $res -Depth 6))
'''


def run_wic(files, outdir):
    os.makedirs(outdir, exist_ok=True)
    lst = os.path.join(outdir, 'files.txt')
    with open(lst, 'w', encoding='utf-8') as f:
        f.write('\n'.join(files))
    script = PS_DECODE.replace('__LIST__', lst.replace("'", "''")).replace('__OUT__', outdir.replace("'", "''"))
    enc = base64.b64encode(script.encode('utf-16-le')).decode('ascii')
    r = subprocess.run(['powershell', '-NoProfile', '-NonInteractive', '-EncodedCommand', enc],
                       capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError('PowerShell failed: ' + r.stderr[-2000:])
    with open(os.path.join(outdir, 'wic.json'), encoding='utf-8-sig') as f:
        res = json.load(f)
    if isinstance(res, dict):
        res = [res]
    return {e['file']: e for e in res}


def read_sidecar_rgba(path):
    with open(path, 'rb') as f:
        d = f.read()
    w, h = struct.unpack('<II', d[:8])
    return w, h, d[8:]


def bgra_to_rgba(b):
    out = bytearray(b)
    out[0::4] = b[2::4]
    out[2::4] = b[0::4]
    return bytes(out)


def psnr(a, b, channels=(0, 1, 2), mask=None):
    se = 0
    n = 0
    for i in range(0, len(a), 4):
        if mask is not None and not mask[i >> 2]:
            continue
        for c in channels:
            d = a[i + c] - b[i + c]
            se += d * d
            n += 1
    if n == 0:
        return float('inf')
    if se == 0:
        return float('inf')
    return 10 * math.log10(255.0 * 255.0 * n / se)


def lossy_threshold(q):
    """Loose PSNR floor (dB, RGB) for the suite's smooth/shape content."""
    return 30.0 - 0.1 * q


def wincheck(outdir, keep=False):
    with open(os.path.join(outdir, 'cases.json'), encoding='utf-8') as f:
        doc = json.load(f)
    cases = doc['cases']
    tmp = os.path.join(outdir, '_wic')
    files = [os.path.abspath(os.path.join(outdir, c['file'])) for c in cases]
    t0 = time.time()
    wic = run_wic(files, tmp)
    print('WIC decode of %d files took %.1fs' % (len(files), time.time() - t0))
    results = []
    summary = {}

    def tally(kind, ok):
        s = summary.setdefault(kind, [0, 0])
        s[0 if ok else 1] += 1

    for c in cases:
        name = c['file'][:-5]
        e = wic.get(name)
        r = {'file': c['file'], 'kind': c['kind']}
        if e is None or not e.get('ok'):
            r['status'] = 'decode_failed'
            r['error'] = e.get('error') if e else 'missing'
            tally(c['kind'], False)
            results.append(r)
            continue
        frs = e['frames']
        r['wic_frames'] = len(frs)
        r['wic_format'] = frs[0]['fmt'] if frs else None

        def frame_bytes(i):
            with open(os.path.join(tmp, '%s.f%d.bgra' % (name, i)), 'rb') as f:
                return bgra_to_rgba(f.read())
        if c['kind'] == 'lossless':
            w, h, exp = read_sidecar_rgba(os.path.join(outdir, c['sidecars']['rgba']))
            got = frame_bytes(0)
            if (frs[0]['w'], frs[0]['h']) != (w, h):
                r['status'] = 'size_mismatch'
                r['wic_size'] = [frs[0]['w'], frs[0]['h']]
            elif got == exp:
                r['status'] = 'exact'
            else:
                bad = [i for i in range(0, len(exp), 4) if got[i:i + 4] != exp[i:i + 4]]
                r['status'] = 'mismatch'
                r['bad_pixels'] = len(bad)
                r['first_bad'] = [bad[0] // 4, list(exp[bad[0]:bad[0] + 4]), list(got[bad[0]:bad[0] + 4])]
                r['bad_only_transparent'] = all(exp[i + 3] == 0 for i in bad)
                r['bad_alpha_only'] = all(exp[i:i + 3] == got[i:i + 3] for i in bad)
                if c.get('hint_mismatch') and r['bad_alpha_only'] and all(got[i + 3] == 255 for i in bad):
                    # Windows picks an opaque pixel format from the alpha hint
                    # (alpha_is_used / VP8X alpha flag); RFC 9649 says the
                    # hint should not change decoding.  RGB is exact.
                    r['status'] = 'rgb_exact_alpha_dropped_by_hint'
            if r['status'] == 'rgb_exact_alpha_dropped_by_hint':
                tally('lossless_hint_mismatch', True)
            else:
                tally('lossless', r['status'] == 'exact')
        elif c['kind'] in ('lossy', 'lossy_alpha'):
            w, h, src = read_sidecar_rgba(os.path.join(outdir, c['sidecars']['src_rgba']))
            got = frame_bytes(0)
            if (frs[0]['w'], frs[0]['h']) != (w, h):
                r['status'] = 'size_mismatch'
                r['wic_size'] = [frs[0]['w'], frs[0]['h']]
                tally(c['kind'], False)
                results.append(r)
                continue
            if c['kind'] == 'lossy_alpha':
                amask = [src[i + 3] == 255 for i in range(0, len(src), 4)]
                r['alpha_exact'] = all(got[i + 3] == src[i + 3] for i in range(0, len(src), 4))
            else:
                amask = None
                r['alpha_exact'] = all(got[i + 3] == 255 for i in range(0, len(src), 4))
            r['psnr_src'] = round(psnr(got, src, mask=amask), 2)
            if 'yuv' in c['sidecars']:
                with open(os.path.join(outdir, c['sidecars']['yuv']), 'rb') as f:
                    d = f.read()
                yw, yh = struct.unpack('<II', d[:8])
                cw2, ch2 = (yw + 1) >> 1, (yh + 1) >> 1
                Y = d[8:8 + yw * yh]
                U = d[8 + yw * yh:8 + yw * yh + cw2 * ch2]
                V = d[8 + yw * yh + cw2 * ch2:]
                rec = argb_to_rgba(yuv_to_rgb_fancy(Y, U, V, yw, yh, yw, cw2))
                r['psnr_recon'] = round(psnr(got, rec, mask=amask), 2)
                md = 0
                for i in range(0, len(rec), 4):
                    if amask is None or amask[i >> 2]:
                        for cc in range(3):
                            dd = abs(got[i + cc] - rec[i + cc])
                            if dd > md:
                                md = dd
                r['maxdiff_recon'] = md
            exp_psnr = c.get('psnr_expected', 0)
            # noise and hard chroma edges cannot reach the floor (4:2:0 limits them)
            thr = min(lossy_threshold(c.get('q', 40)), exp_psnr - 1.0)
            r['psnr_expected'] = exp_psnr
            # The decode must be as close to the source as the encoder's own
            # reconstruction (no drift), above a loose quantizer-dependent floor,
            # and (no loop filter) within colour-conversion rounding of the
            # encoder's YUV.
            ok = r['alpha_exact'] and min(r['psnr_src'], 99) >= thr
            if 'psnr_recon' in r:
                ok = ok and r['psnr_recon'] >= 40.0 and abs(min(r['psnr_src'], 99) - exp_psnr) <= 1.0
            else:
                ok = ok and min(r['psnr_src'], 99) >= exp_psnr - 1.5
            r['psnr_floor'] = round(thr, 2)
            r['status'] = 'ok' if ok else 'poor'
            tally(c['kind'], ok)
        else:  # animation
            with open(os.path.join(outdir, c['sidecars']['frames']), 'rb') as f:
                d = f.read()
            cw, ch, n = struct.unpack('<III', d[:12])
            fsz = cw * ch * 4
            exp = []
            off = 12
            for i in range(n):
                exp.append((struct.unpack('<I', d[off:off + 4])[0], d[off + 4:off + 4 + fsz]))
                off += 4 + fsz
            masks = None
            if 'fmask' in c['sidecars']:
                with open(os.path.join(outdir, c['sidecars']['fmask']), 'rb') as f:
                    md = f.read()[12:]
                masks = [md[i * cw * ch:(i + 1) * cw * ch] for i in range(n)]
            r['expected_frames'] = n
            sizes = [(fi['w'], fi['h']) for fi in frs]
            r['wic_sizes'] = sorted(set(sizes))
            wd = [fi.get('duration') for fi in frs]
            if all(v is None for v in wd) and e.get('loop_count') is None:
                # WIC exposes no ANIM/ANMF metadata (seen for one-frame animations)
                r['wic_animation_metadata'] = False
                r['durations_match'] = r['loop_count_match'] = True
            else:
                r['durations_match'] = wd == [x[0] for x in exp]
                if not r['durations_match']:
                    r['wic_durations'] = wd
                r['loop_count_match'] = e.get('loop_count') == c['loop_count']
            if len(frs) == n and all(s == (cw, ch) for s in sizes):
                per = []
                for i in range(n):
                    got = frame_bytes(i)
                    want = exp[i][1]
                    bad = 0
                    n1 = n2 = 0
                    worst1 = worst2 = 0
                    se1 = 0
                    for p in range(cw * ch):
                        m = masks[i][p] if masks else 0
                        g = got[4 * p:4 * p + 4]
                        x = want[4 * p:4 * p + 4]
                        if m == 0:
                            if g != x:
                                bad += 1
                        elif m == 1:
                            # alpha exact; RGB from a lossy frame (meaningless at alpha 0)
                            if g[3] != x[3]:
                                bad += 1
                            elif x[3]:
                                n1 += 1
                                for k in range(3):
                                    dd = g[k] - x[k]
                                    se1 += dd * dd
                                    worst1 = max(worst1, abs(dd))
                        else:
                            n2 += 1
                            if abs(g[3] - x[3]) > 2:
                                bad += 1
                            worst2 = max(worst2, max(abs(g[k] - x[k]) for k in range(3)) if x[3] else 0)
                    e = {'bad_pixels': bad}
                    if n1:
                        e['lossy_pixels'] = n1
                        e['lossy_rgb_psnr'] = round(10 * math.log10(255.0 * 255 * 3 * n1 / se1), 2) if se1 else 99.0
                        e['lossy_rgb_maxdiff'] = worst1
                    if n2:
                        e['blend_pixels'] = n2
                        e['blend_rgb_maxdiff'] = worst2
                    per.append(e)
                r['per_frame'] = per
                ok = all(p['bad_pixels'] == 0 for p in per)
                ok = ok and all(p.get('lossy_rgb_psnr', 99) >= 24 for p in per)
                ok = ok and all(p.get('blend_rgb_maxdiff', 0) <= (64 if c['exact'] is False and
                                                                   any(f['codec'] != 'lossless' for f in c['frames'])
                                                                   else 2) for p in per)
                ok = ok and r['durations_match'] and r['loop_count_match']
                r['status'] = ('exact' if all(c['frames_exact']) else 'ok') if ok else 'mismatch'
            else:
                r['status'] = 'frame_layout_differs'
            tally('animation', r['status'] in ('exact', 'ok'))
        results.append(r)
    with open(os.path.join(outdir, 'wincheck.json'), 'w', encoding='utf-8') as f:
        json.dump({'summary': summary, 'results': results}, f, indent=1)
    if not keep:
        for fn in os.listdir(tmp):
            os.remove(os.path.join(tmp, fn))
        os.rmdir(tmp)
    print('summary (pass, fail):', json.dumps(summary))
    lossy = [r for r in results if r['kind'] in ('lossy', 'lossy_alpha') and 'psnr_src' in r]
    if lossy:
        dif = [abs(min(r['psnr_src'], 99) - r['psnr_expected']) for r in lossy if 'psnr_recon' in r]
        rec = [r['psnr_recon'] for r in lossy if 'psnr_recon' in r]
        md = [r['maxdiff_recon'] for r in lossy if 'maxdiff_recon' in r]
        print('lossy: %d files, %d with .yuv: decode vs encoder reconstruction PSNR min %.2f dB, max RGB diff %d; '
              '|PSNR(src) - expected| max %.3f dB' % (len(lossy), len(rec), min(rec), max(md), max(dif)))
    for r in results:
        if r['status'] not in ('exact', 'ok'):
            print('  %-34s %s %s' % (r['file'], r['status'],
                                     {k: v for k, v in r.items() if k not in ('file', 'status', 'kind')}))
    return summary, results


# ===========================================================================

def main(argv=None):
    ap = argparse.ArgumentParser(description='WebP test-stream generator (RFC 9649 / RFC 6386)')
    sub = ap.add_subparsers(dest='cmd', required=True)
    a = sub.add_parser('suite', help='write the test suite')
    a.add_argument('outdir')
    a.add_argument('--seed', type=int, default=1)
    a.add_argument('--no-verify', action='store_true', help='skip the internal VP8L decode check')
    b = sub.add_parser('wincheck', help='decode a suite with Windows WIC and compare')
    b.add_argument('outdir')
    b.add_argument('--keep', action='store_true', help='keep the decoded frames in OUTDIR\\_wic')
    sub.add_parser('selftest', help='internal round-trip tests')
    args = ap.parse_args(argv)
    if args.cmd == 'suite':
        build_suite(args.outdir, args.seed, not args.no_verify)
    elif args.cmd == 'wincheck':
        summary, _ = wincheck(args.outdir, args.keep)
        bad = sum(v[1] for v in summary.values())
        return 1 if bad else 0
    else:
        selftest()
    return 0


if __name__ == '__main__':
    sys.exit(main())
