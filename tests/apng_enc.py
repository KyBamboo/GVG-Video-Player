#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""
apng_enc.py - APNG (animated PNG) test-file generator and checker for the
player's own APNG decoder.

Written only from the W3C "Portable Network Graphics (PNG) Specification
(Third Edition)", https://www.w3.org/TR/png-3/ : 4.9 (APNG frame-based
animation, sequence numbers, output buffer, canvas), 5.6 (chunk ordering),
7.3 / 12.7 (filters), 8.2 (Adam7), 11.2.3 (PLTE), 11.3.2.1 (tRNS),
11.3.6 (acTL, fcTL, fdAT), 12.8 (IDAT), 13.1 (error handling), 13.12
(sample depth rescaling), 13.16 (alpha channel processing).  No other PNG or
APNG implementation was read.  Python 3.11 standard library only.

Commands
  py -3.11 tests\\apng_enc.py suite OUTDIR
      Writes the suite (234 .png files with sidecars, about 15 MB) and
      OUTDIR\\cases.json.  Old *.png/*.frames/*.fmask in OUTDIR are removed.
      Deterministic: every case seeds its own generator from its name.
  py -3.11 tests\\apng_enc.py verify OUTDIR
      Reads every file back with the separate minimal parser and decoder at
      the end of this script (chunk CRCs, chunk order, sequence numbers, fcTL
      regions inside the canvas, IDAT/fdAT data inflating to exactly the
      right size, then unfiltering, Adam7, sample conversion and composition
      done again) and checks the result against the sidecars and cases.json.

Coverage: every colour type and bit depth (grey 1/2/4/8/16, RGB 8/16,
palette 1/2/4/8, grey+alpha 8/16, RGBA 8/16) with and without tRNS where
allowed, each non-interlaced and Adam7; frame regions at offsets, at the
canvas edges, 1x1, 2x3, whole canvas; 1x1, 1xN, Nx1 and 640x480 canvases;
60 frames; all dispose_op x blend_op pairs, consecutive "previous"
disposals, a first frame with dispose 2; over blends of partial alpha onto
partial alpha; delays (den 0, num 0, 1/3 s, 65535 s, ...); num_plays;
IDAT/fdAT split over many chunks incl. zero-length ones; tEXt and an unknown
ancillary chunk between frames; default image shown and hidden; num_frames 1;
plain PNGs; broken files (see their "why" in cases.json).

Sidecars (all integers little-endian u32)
  NAME.frames  canvas width, height, frame count; then per frame as shown:
               delay in ms (delay_num/delay_den s, den 0 -> 100, rounded to
               nearest, halves up, no minimum applied) and width*height*4 bytes
               RGBA (8-bit, straight alpha): the output buffer right after the
               frame is rendered, before its dispose_op.  Pixels with alpha 0
               are written as 0,0,0,0 (their colour is not compared).
               Static cases: one frame, the default image, delay 0.
  NAME.fmask   width, height, count, then per frame width*height bytes:
               0 = exact, 2 = an over blend mixed two partially transparent
               values here (compare +-2 on all four channels).
cases.json: list of {file, features, frames, static, why, canvas, format,
interlace, apng, num_frames, num_plays, default_in_animation, delays_ms,
error}.  "error" names the kind of error the file holds (seq, order, region,
num_frames, data, default_fctl, missing_fdat, bad_op, crc, truncated) or null.

Composition rules and where they come from
  * Output buffer: "the output buffer shall be completely initialized to a
    fully transparent black rectangle" with the IHDR width and height (4.9).
  * Default image: "The static image may be included as the first frame of
    the animation by the presence of a single fcTL chunk before IDAT.
    Otherwise, the static image is not part of the animation." (4.9)
  * dispose_op (11.3.6.2): 0 NONE "the contents of the output buffer are left
    as is"; 1 BACKGROUND "the frame's region of the output buffer is to be
    cleared to fully transparent black"; 2 PREVIOUS "reverted to the previous
    contents"; "If the first fcTL chunk uses a dispose_op of
    APNG_DISPOSE_OP_PREVIOUS it should be treated as
    APNG_DISPOSE_OP_BACKGROUND."
  * blend_op (11.3.6.2): 0 SOURCE "all color components of the frame,
    including alpha, overwrite the current contents of the frame's output
    buffer region"; 1 OVER "composited onto the output buffer based on its
    alpha, using a simple OVER operation as described in Alpha Channel
    Processing".  13.16 gives output = alpha*foreground + (1-alpha)*background
    (fractions 0..1) and rounds with +0.5; it only covers an opaque
    background, so where the buffer pixel is itself partially transparent the
    standard straight-alpha over is used: A = As + Ad(1-As),
    C = (Cs*As + Cd*Ad*(1-As)) / A, in floating point from the 8-bit values,
    rounded; those pixels get fmask 2.  As = 0 leaves the pixel, As = 1 or
    Ad = 0 copies the source, Ad = 1 is the 13.16 formula (exact).  Blending
    is done on the stored values (the suite has no gAMA/sRGB/iCCP/cICP).
  * Delay: "If the denominator is 0, it is to be treated as if it were 100."
  * Sample depth (13.12): output = floor(input*MAXOUT/MAXIN + 0.5): exact
    v*255/(2^b-1) for 1/2/4 bits, round(v*255/65535) for 16 bits.
  * tRNS (13.12): "the comparison shall be done exactly" and before reducing
    sample precision (16-bit files hold values one off the key); palette
    entries past the end of tRNS are opaque (11.3.2.1).
  * Frames inherit PLTE/tRNS and use "the same bit depth, color type,
    compression method, filter method, interlace method" (11.3.6.3), so an
    interlaced file's frames are Adam7 at the frame's own size.
  * Errors (13.1): "decoders should discard all subsequent frames, stop the
    animation, and revert to displaying the static image"; "A decoder which
    detects an error before the animation has started should display the
    static image"; "Decoders shall treat out-of-order APNG chunks as an
    error."  So every broken file is "static".  "To be recognized as an APNG,
    an acTL chunk must appear in the stream before any IDAT chunks" (4.9), so
    files with no acTL there are plain PNGs (static, not errors).
"""

import argparse
import json
import math
import os
import random
import struct
import sys
import zlib

SIG = b'\x89PNG\r\n\x1a\n'
NCH = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}
ADAM7 = ((0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4),
         (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2))
CT_NAME = {0: 'grey', 2: 'rgb', 3: 'palette', 4: 'grey_alpha', 6: 'rgba'}


def rnd(x):
    return int(math.floor(x + 0.5))


def delay_ms(dn, dd):
    dd = dd or 100
    return (2 * dn * 1000 + dd) // (2 * dd)


# --------------------------------------------------------------------------
# Pixel formats

FKEYS = {
    'g1': (0, 1, 0), 'g2': (0, 2, 0), 'g4': (0, 4, 0), 'g8': (0, 8, 0), 'g16': (0, 16, 0),
    'g1t': (0, 1, 1), 'g2t': (0, 2, 1), 'g4t': (0, 4, 1), 'g8t': (0, 8, 1), 'g16t': (0, 16, 1),
    'rgb8': (2, 8, 0), 'rgb16': (2, 16, 0), 'rgb8t': (2, 8, 1), 'rgb16t': (2, 16, 1),
    'p1': (3, 1, 0), 'p2': (3, 2, 0), 'p4': (3, 4, 0), 'p8': (3, 8, 0),
    'p1t': (3, 1, 1), 'p2t': (3, 2, 1), 'p4t': (3, 4, 1), 'p8t': (3, 8, 1),
    'ga8': (4, 8, 0), 'ga16': (4, 16, 0), 'rgba8': (6, 8, 0), 'rgba16': (6, 16, 0),
}


class Fmt:
    def __init__(self, key, rng):
        ct, bd, t = FKEYS[key]
        self.key, self.ct, self.bd = key, ct, bd
        self.nch = NCH[ct]
        self.maxv = (1 << bd) - 1
        self.plte = None
        self.trns = None
        mv = self.maxv
        if ct == 3:
            n = {1: 2, 2: rng.choice([3, 4]), 4: rng.choice([11, 16]), 8: rng.choice([199, 256])}[bd]
            self.plte = [(rng.randrange(256), rng.randrange(256), rng.randrange(256)) for _ in range(n)]
            if t:
                if bd == 1:
                    self.trns = [rng.choice([0, rng.randint(1, 254)])]
                else:
                    tl = rng.randint(2, n) if rng.random() < 0.5 else rng.randint(2, max(2, n // 2))
                    al = [0, 255]
                    while len(al) < tl:
                        al.append(rng.choice([0, 255, rng.randint(1, 254), rng.randint(1, 254)]))
                    rng.shuffle(al)
                    self.trns = al
            n = len(self.plte)
            al = [self.trns[i] if self.trns and i < len(self.trns) else 255 for i in range(n)]
            self.pal_alpha = al
            self.idx = {'clear': [i for i in range(n) if al[i] == 0],
                        'opaque': [i for i in range(n) if al[i] == 255],
                        'partial': [i for i in range(n) if 0 < al[i] < 255]}
            assert self.idx['clear'] or self.idx['opaque']
        elif t:
            if ct == 0:
                self.trns = (rng.randint(0, mv),)
            else:
                self.trns = (rng.randint(0, mv), rng.randint(0, mv), rng.randint(0, mv))
        self.bpp = max(1, self.nch * bd // 8)
        self.sc = None if bd == 16 else [v * 255 // mv for v in range(mv + 1)]

    def desc(self):
        s = '%s %d-bit' % (CT_NAME[self.ct], self.bd)
        if self.trns is not None:
            s += ' + tRNS'
        return s

    def s8(self, v):
        return self.sc[v] if self.sc is not None else (2 * v + 257) // 514

    def rowbytes(self, w):
        return (w * self.nch * self.bd + 7) // 8

    def to_rgba(self, rows, w, h):
        out = bytearray(w * h * 4)
        p = 0
        ct, t, s8 = self.ct, self.trns, self.s8
        for row in rows:
            if ct == 0:
                for v in row:
                    g = s8(v)
                    out[p] = out[p + 1] = out[p + 2] = g
                    out[p + 3] = 0 if (t is not None and v == t[0]) else 255
                    p += 4
            elif ct == 2:
                for i in range(0, len(row), 3):
                    r, g, b = row[i], row[i + 1], row[i + 2]
                    out[p], out[p + 1], out[p + 2] = s8(r), s8(g), s8(b)
                    out[p + 3] = 0 if (t is not None and (r, g, b) == t) else 255
                    p += 4
            elif ct == 3:
                for v in row:
                    r, g, b = self.plte[v]
                    out[p], out[p + 1], out[p + 2], out[p + 3] = r, g, b, self.pal_alpha[v]
                    p += 4
            elif ct == 4:
                for i in range(0, len(row), 2):
                    g = s8(row[i])
                    out[p] = out[p + 1] = out[p + 2] = g
                    out[p + 3] = s8(row[i + 1])
                    p += 4
            else:
                for i in range(0, len(row), 4):
                    out[p], out[p + 1], out[p + 2], out[p + 3] = (
                        s8(row[i]), s8(row[i + 1]), s8(row[i + 2]), s8(row[i + 3]))
                    p += 4
        return out

    # one stored pixel (list of samples) of an alpha class:
    # any / opaque / clear / partial / nonpartial (8-bit alpha 0 or 255)
    def pick(self, rng, cls):
        ct, mv, t = self.ct, self.maxv, self.trns
        if ct == 3:
            L = self.idx
            if cls == 'any':
                return [rng.randrange(len(self.plte))]
            if cls == 'nonpartial':
                cand = L['clear'] + L['opaque']
            else:
                cand = L[cls]
            if not cand:
                cand = list(range(len(self.plte))) if cls == 'partial' else L['clear'] + L['opaque']
            return [rng.choice(cand)]
        if ct in (0, 2):
            n = self.nch
            want_clear = t is not None and (cls == 'clear' or (cls == 'any' and rng.random() < 0.15)
                                            or (cls == 'nonpartial' and rng.random() < 0.3))
            if want_clear:
                return list(t)
            if t is not None and rng.random() < 0.3:
                v = list(t)
                c = rng.randrange(n)
                if mv == 1:
                    v[c] ^= 1
                else:
                    d = rng.choice((-1, 1))
                    if not 0 <= v[c] + d <= mv:
                        d = -d
                    v[c] += d
                return v
            while True:
                v = [rng.randint(0, mv) for _ in range(n)]
                if t is None or tuple(v) != t:
                    return v
        col = [rng.randint(0, mv) for _ in range(self.nch - 1)]
        if cls == 'any':
            return col + [rng.randint(0, mv)]
        if cls == 'nonpartial':
            cls = 'clear' if rng.random() < 0.4 else 'opaque'
        if cls == 'clear':
            a = 0 if self.bd == 8 else rng.choice([0, rng.randint(0, 128)])
        elif cls == 'opaque':
            a = mv if self.bd == 8 else rng.choice([65535, rng.randint(65407, 65535)])
        else:
            a = rng.randint(1, 254) if self.bd == 8 else rng.randint(129, 65406)
        return col + [a]


def draw_cls(rng, mode):
    if mode == 'opaque':
        return 'opaque'
    if mode == 'binary':
        return 'clear' if rng.random() < 0.3 else 'opaque'
    if mode == 'mixed':
        r = rng.random()
        return 'clear' if r < 0.2 else ('opaque' if r < 0.6 else 'partial')
    if mode == 'partial':
        return 'partial'
    return 'any'


def up16(v8, j):
    return min(65535, max(0, v8 * 257 + j))


def smooth_px(fmt, cx, cy, k, alpha, nonpartial, canvas):
    W, H = canvas
    i1 = (cx * 4 + k * 24) & 255
    i2 = (cy * 4 + k * 12) & 255
    i3 = ((cx + cy) * 2 + k * 40) & 255
    ccx, ccy = (k * 37 + W // 3) % max(W, 1), (k * 23 + H // 3) % max(H, 1)
    r = max(W, H) / 4.0 + 2
    d = math.hypot(cx - ccx, cy - ccy)
    if alpha == 'opaque':
        a8 = 255
    elif alpha == 'binary':
        a8 = 255 if d < r else 0
    else:
        a8 = 255 if d < r else (0 if d > 1.6 * r else int(255 * (1.6 * r - d) / (0.6 * r)) | 1)
        a8 = min(a8, 254) if a8 not in (0, 255) and d >= r else a8
    if nonpartial and 0 < a8 < 255:
        a8 = 255
    j = ((cx * 31 + cy * 17) % 257) - 128
    ct, bd, mv, t = fmt.ct, fmt.bd, fmt.maxv, fmt.trns
    if ct == 3:
        L = fmt.idx
        cls = 'opaque' if a8 == 255 else ('clear' if a8 == 0 else 'partial')
        cand = L[cls] or L['opaque'] or L['clear']
        return [cand[(i1 // 8 + i2 // 16) % len(cand)]]
    if bd == 16:
        conv = lambda v8: up16(v8, j)
    else:
        conv = lambda v8: v8 * mv // 255
    if ct == 0:
        v = [conv(i1)]
    elif ct == 2:
        v = [conv(i1), conv(i2), conv(i3)]
    elif ct == 4:
        return [conv(i1), conv(a8) if bd == 16 else a8]
    else:
        return [conv(i1), conv(i2), conv(i3), conv(a8) if bd == 16 else a8]
    if t is not None and alpha in ('opaque',) and tuple(v) == t:
        v[0] = v[0] ^ 1
    return v


def gen_image(fmt, w, h, rng, alpha='mixed', style='noise', forbid=None, off=(0, 0), k=0,
              canvas=(1, 1)):
    rows = []
    bs = int(style[6:]) if style.startswith('blocks') else 0
    cache = {}
    for y in range(h):
        row = []
        cy = off[1] + y
        for x in range(w):
            cx = off[0] + x
            np_ = forbid is not None and forbid(cx, cy)
            if style == 'smooth':
                px = smooth_px(fmt, cx, cy, k, alpha, np_, canvas)
            elif bs:
                key = (cx // bs, cy // bs)
                if key not in cache:
                    cls = draw_cls(rng, alpha)
                    cache[key] = (cls, fmt.pick(rng, cls))
                cls, px = cache[key]
                if np_ and cls in ('partial', 'any'):
                    px = fmt.pick(rng, 'nonpartial')
            else:
                cls = draw_cls(rng, alpha)
                if np_ and cls in ('partial', 'any'):
                    cls = 'nonpartial'
                px = fmt.pick(rng, cls)
            row.extend(px)
        rows.append(row)
    return rows


# --------------------------------------------------------------------------
# PNG encoding

def pack_row(fmt, s):
    bd = fmt.bd
    if bd == 8:
        return bytes(s)
    if bd == 16:
        out = bytearray(2 * len(s))
        out[0::2] = bytes(v >> 8 for v in s)
        out[1::2] = bytes(v & 255 for v in s)
        return bytes(out)
    out = bytearray()
    acc = nb = 0
    for v in s:
        acc = (acc << bd) | v
        nb += bd
        if nb == 8:
            out.append(acc)
            acc = nb = 0
    if nb:
        out.append(acc << (8 - nb))
    return bytes(out)


def paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def filter_row(ft, row, prev, bpp):
    n = len(row)
    if ft == 0:
        return row
    out = bytearray(n)
    if ft == 1:
        for i in range(n):
            out[i] = (row[i] - (row[i - bpp] if i >= bpp else 0)) & 255
    elif ft == 2:
        for i in range(n):
            out[i] = (row[i] - prev[i]) & 255
    elif ft == 3:
        for i in range(n):
            out[i] = (row[i] - (((row[i - bpp] if i >= bpp else 0) + prev[i]) >> 1)) & 255
    else:
        for i in range(n):
            if i >= bpp:
                out[i] = (row[i] - paeth(row[i - bpp], prev[i], prev[i - bpp])) & 255
            else:
                out[i] = (row[i] - paeth(0, prev[i], 0)) & 255
    return bytes(out)


def encode_image(fmt, w, h, rows, il, fseed=0, ftype=None):
    nch = fmt.nch
    out = bytearray()
    nrow = 0
    for (x0, y0, dx, dy) in (ADAM7 if il else ((0, 0, 1, 1),)):
        if x0 >= w or y0 >= h:
            continue
        pw = (w - x0 + dx - 1) // dx
        prev = bytes(fmt.rowbytes(pw))
        for y in range(y0, h, dy):
            row = rows[y]
            if dx == 1:
                s = row
            else:
                s = [row[x * nch + c] for x in range(x0, w, dx) for c in range(nch)]
            packed = pack_row(fmt, s)
            ft = (nrow + fseed) % 5 if ftype is None else ftype
            out.append(ft)
            out += filter_row(ft, packed, prev, fmt.bpp)
            prev = packed
            nrow += 1
    return bytes(out)


def compress(raw, level=6, wbits=15):
    co = zlib.compressobj(level, zlib.DEFLATED, wbits)
    return co.compress(raw) + co.flush()


def split_bytes(data, mode):
    if mode == 1 or mode is None:
        return [data]
    if mode == 'bytes':
        return [data[i:i + 1] for i in range(len(data))] or [b'']
    if isinstance(mode, str) and mode.startswith('z'):
        parts = split_bytes(data, int(mode[1:]))
        out = [b'']
        for p in parts:
            out += [p, b'']
        return out
    n = max(1, min(mode, len(data)))
    step = len(data) / n
    cuts = [int(round(i * step)) for i in range(n + 1)]
    return [data[cuts[i]:cuts[i + 1]] for i in range(n)]


def text_chunk(s):
    return (b'tEXt', b'Comment\x00' + s.encode('latin-1'))


# --------------------------------------------------------------------------
# A test case: builds the frames, renders the expected output, writes files

class Case:
    def __init__(self, name, fkey, W, H, il=0, why='', features=()):
        self.name = name
        self.rng = random.Random(zlib.crc32(name.encode()))
        self.fmt = Fmt(fkey, self.rng)
        self.W, self.H, self.il = W, H, il
        self.why = why
        self.features = set(features)
        self.buf = bytearray(W * H * 4)
        self.mask = bytearray(W * H)
        self.out = []
        self.dfr = None
        self.default_rows = None
        self.frames = []
        self.k = 0
        self.level, self.wbits = 6, 15
        self.anim_ops = []

    # default image; in_anim: it is frame 0 (fcTL before IDAT)
    def default(self, in_anim=True, delay=(1, 10), dop=0, bop=0, alpha='mixed', style='noise',
                rows=None):
        W, H = self.W, self.H
        if rows is None:
            rows = gen_image(self.fmt, W, H, self.rng, alpha, style, None, (0, 0), self.k, (W, H))
        self.default_rows = rows
        self.default_rgba = self.fmt.to_rgba(rows, W, H)
        if in_anim:
            self.dfr = dict(x=0, y=0, w=W, h=H, dn=delay[0], dd=delay[1], dop=dop, bop=bop,
                            fi=-1)
            self._render(self.dfr, self.default_rgba)
        self.k += 1
        return self

    def frame(self, x, y, w, h, delay=(1, 10), dop=0, bop=0, alpha='mixed', style='noise',
              split=1, pre=(), mid=(), ftype=None, level=None, render=True):
        W, H = self.W, self.H
        ok = render and w > 0 and h > 0 and x + w <= W and y + h <= H
        forbid = None
        if bop == 1 and ok:
            m = self.mask
            forbid = lambda cx, cy: m[cy * W + cx] == 2
        rows = gen_image(self.fmt, w, h, self.rng, alpha, style, forbid, (x, y), self.k, (W, H))
        fr = dict(x=x, y=y, w=w, h=h, dn=delay[0], dd=delay[1], dop=dop, bop=bop, rows=rows,
                  split=split, pre=list(pre), mid=list(mid), ftype=ftype, level=level,
                  fi=len(self.frames))
        if ok:
            self._render(fr, self.fmt.to_rgba(rows, w, h))
        self.frames.append(fr)
        self.k += 1
        return fr

    def _render(self, fr, rgba):
        W = self.W
        buf, mask = self.buf, self.mask
        x0, y0, w, h = fr['x'], fr['y'], fr['w'], fr['h']
        first = not self.out
        dop, bop = fr['dop'], fr['bop']
        self.anim_ops.append((dop, bop))
        if dop == 2 and first:
            dop = 1
        saved = None
        if dop == 2:
            saved = [(bytes(buf[((y0 + j) * W + x0) * 4:((y0 + j) * W + x0 + w) * 4]),
                      bytes(mask[(y0 + j) * W + x0:(y0 + j) * W + x0 + w])) for j in range(h)]
        for j in range(h):
            for i in range(w):
                s = (j * w + i) * 4
                sa = rgba[s + 3]
                q = (y0 + j) * W + x0 + i
                d = q * 4
                if bop == 0 or sa == 255:
                    buf[d:d + 4] = rgba[s:s + 4]
                    mask[q] = 0
                    continue
                if sa == 0:
                    continue
                da = buf[d + 3]
                if da == 0:
                    buf[d:d + 4] = rgba[s:s + 4]
                    mask[q] = 0
                elif da == 255:
                    assert mask[q] == 0, 'partial blend onto an inexact pixel'
                    for c in range(3):
                        buf[d + c] = (2 * (sa * rgba[s + c] + (255 - sa) * buf[d + c]) + 255) // 510
                    mask[q] = 0
                else:
                    assert mask[q] == 0, 'partial blend onto an inexact pixel'
                    fa, fd = sa / 255.0, da / 255.0
                    oa = fa + fd * (1.0 - fa)
                    for c in range(3):
                        buf[d + c] = rnd((rgba[s + c] * fa + buf[d + c] * fd * (1.0 - fa)) / oa)
                    buf[d + 3] = rnd(oa * 255.0)
                    mask[q] = 2
                    self.features.add('over_partial_on_partial')
        self.out.append((delay_ms(fr['dn'], fr['dd']), normalized(buf), bytes(mask)))
        if dop == 1:
            for j in range(h):
                q = (y0 + j) * W + x0
                buf[q * 4:(q + w) * 4] = bytes(w * 4)
                mask[q:q + w] = bytes(w)
        elif dop == 2:
            for j in range(h):
                q = (y0 + j) * W + x0
                buf[q * 4:(q + w) * 4] = saved[j][0]
                mask[q:q + w] = saved[j][1]

    def _fdata(self, fr, w, h, rows, fseed):
        raw = encode_image(self.fmt, w, h, rows, self.il, fseed, fr.get('ftype'))
        if fr.get('short'):
            raw = raw[:len(raw) - fr['short']]
        z = compress(raw, fr.get('level') if fr.get('level') is not None else self.level, self.wbits)
        if fr.get('zcut'):
            z = z[:len(z) - fr['zcut']]
        return z

    def build(self, plays=0, actl_pos='ihdr', idat_split=1, pre_idat=(), tail=(), reorder=None,
              mutate=None, cut=None, error=None, num_frames=None, why=None, features=()):
        W, H, fmt = self.W, self.H, self.fmt
        if why:
            self.why = why
        self.features |= set(features)
        ch = [dict(t=b'IHDR', d=struct.pack('>IIBBBBB', W, H, fmt.bd, fmt.ct, 0, 0, self.il))]
        nf = (1 if self.dfr else 0) + len(self.frames)
        if num_frames is not None:
            nf = num_frames
        actl = dict(t=b'acTL', nf=nf, plays=plays)
        if actl_pos == 'ihdr':
            ch.append(actl)
        if fmt.plte:
            ch.append(dict(t=b'PLTE', d=b''.join(bytes(e) for e in fmt.plte)))
        if fmt.trns is not None:
            if fmt.ct == 3:
                td = bytes(fmt.trns)
            else:
                td = b''.join(struct.pack('>H', v) for v in fmt.trns)
            ch.append(dict(t=b'tRNS', d=td))
        if actl_pos == 'plte':
            ch.append(actl)
        for t, d in pre_idat:
            ch.append(dict(t=t, d=d))
        if self.dfr:
            ch.append(dict(t=b'fcTL', f=self.dfr, fi=-1))
        z = self._fdata({'ftype': getattr(self, 'dftype', None)}, W, H, self.default_rows, 0)
        for p in split_bytes(z, idat_split):
            ch.append(dict(t=b'IDAT', d=p))
        if actl_pos == 'after_idat':
            ch.append(actl)
        for fr in self.frames:
            for t, d in fr['pre']:
                ch.append(dict(t=t, d=d))
            ch.append(dict(t=b'fcTL', f=fr, fi=fr['fi']))
            for t, d in fr['mid']:
                ch.append(dict(t=t, d=d))
            z = self._fdata(fr, fr['w'], fr['h'], fr['rows'], fr['fi'] + 1)
            for p in split_bytes(z, fr['split']):
                ch.append(dict(t=b'fdAT', d=p, fi=fr['fi']))
        for t, d in tail:
            ch.append(dict(t=t, d=d))
        ch.append(dict(t=b'IEND', d=b''))
        if reorder:
            ch = reorder(ch)
        n = 0
        for r in ch:
            if r['t'] in (b'fcTL', b'fdAT'):
                r['seq'] = n
                n += 1
        if mutate:
            mutate(ch)
        data = serialize(ch)
        if cut:
            data = cut(data)
        apng = actl_pos in ('ihdr', 'plte')
        static = (not apng) or error is not None
        if static:
            frames = [(0, normalized(self.default_rgba), bytes(W * H))]
        else:
            frames = self.out
        # features
        f = self.features
        f.add('%s%d' % (CT_NAME[fmt.ct], fmt.bd))
        if fmt.trns is not None:
            f.add('trns_' + {0: 'grey', 2: 'rgb', 3: 'palette'}[fmt.ct])
        if self.il:
            f.add('adam7')
        if not apng:
            f.add('plain_png' if not any(r['t'] in (b'fcTL', b'fdAT', b'acTL') for r in ch)
                  else 'not_apng')
        else:
            f.add('default_in_animation' if self.dfr else 'default_hidden')
            if error:
                f.add('error_' + error)
            ops = [] if error else self.anim_ops
            for dop, bop in ops:
                f.add(('dispose_none', 'dispose_background', 'dispose_previous')[dop])
                f.add(('blend_source', 'blend_over')[bop])
                f.add('ops_%d%d' % (dop, bop))
            if ops and ops[0][0] == 2:
                f.add('first_dispose_previous')
            if any(ops[i][0] == 2 and ops[i + 1][0] == 2 for i in range(len(ops) - 1)):
                f.add('consecutive_previous')
            allf = ([self.dfr] if self.dfr else []) + self.frames
            for fr in allf:
                if fr['dd'] == 0:
                    f.add('delay_den0')
                if fr['dn'] == 0:
                    f.add('delay_num0')
            for fr in ([] if error else self.frames):
                x, y, w, h = fr['x'], fr['y'], fr['w'], fr['h']
                if w == W and h == H and x == 0 and y == 0:
                    f.add('region_full_canvas')
                elif w > 0 and h > 0:
                    if x or y:
                        f.add('region_offset')
                    if x + w == W or y + h == H or x == 0 or y == 0:
                        f.add('region_edge')
                if w == 1 and h == 1:
                    f.add('region_1x1')
                if (w, h) == (2, 3):
                    f.add('region_2x3')
            f.add('num_plays_%s' % ('0' if plays == 0 else 'n'))
            if nf == 1:
                f.add('num_frames_1')
            if len(self.out) >= 40:
                f.add('many_frames')
        if idat_split != 1:
            f.add('idat_split')
        if any(fr['split'] != 1 for fr in self.frames):
            f.add('fdat_split')
        if any((r['t'] in (b'IDAT',) and not r['d']) or (r['t'] == b'fdAT' and not r['d'])
               for r in ch):
            f.add('zero_length_chunks')
        entry = dict(file=self.name + '.png', features=sorted(f), frames=len(frames),
                     static=static, why=self.why, canvas=[W, H], format=fmt.key,
                     interlace=self.il, apng=apng, num_frames=nf if apng else None,
                     num_plays=plays if apng else None,
                     default_in_animation=bool(self.dfr) and apng,
                     delays_ms=[fr[0] for fr in frames], error=error)
        return data, frames, entry


def normalized(buf):
    out = bytearray(buf)
    for p in range(3, len(out), 4):
        if out[p] == 0:
            out[p - 3] = out[p - 2] = out[p - 1] = 0
    return bytes(out)


def serialize(ch):
    out = bytearray(SIG)
    for r in ch:
        t = r['t']
        if t == b'fcTL':
            f = r['f']
            body = struct.pack('>IIIIIHHBB', r['seq'], f['w'], f['h'], f['x'], f['y'],
                               f['dn'], f['dd'], f['dop'], f['bop'])
        elif t == b'fdAT':
            body = struct.pack('>I', r['seq']) + r['d']
        elif t == b'acTL':
            body = struct.pack('>II', r['nf'], r['plays'])
        else:
            body = r['d']
        crc = zlib.crc32(t + body) & 0xffffffff
        if r.get('badcrc'):
            crc ^= 0x00010000
        out += struct.pack('>I', len(body)) + t + body + struct.pack('>I', crc)
    return bytes(out)


def write_case(outdir, data, frames, entry):
    W, H = entry['canvas']
    name = entry['file'][:-4]
    with open(os.path.join(outdir, name + '.png'), 'wb') as fh:
        fh.write(data)
    with open(os.path.join(outdir, name + '.frames'), 'wb') as fh:
        fh.write(struct.pack('<3I', W, H, len(frames)))
        for ms, rgba, _ in frames:
            fh.write(struct.pack('<I', ms))
            fh.write(rgba)
    with open(os.path.join(outdir, name + '.fmask'), 'wb') as fh:
        fh.write(struct.pack('<3I', W, H, len(frames)))
        for _, _, m in frames:
            fh.write(m)


# --------------------------------------------------------------------------
# The suite

COMBOS = [(0, 0), (0, 1), (1, 0), (1, 1), (2, 0), (2, 1)]
DELAYS = [(1, 10), (1, 0), (0, 0), (1, 3), (7, 30), (100, 1000), (1001, 30000), (5, 0), (2, 3),
          (1, 7), (65535, 65535), (33, 1000)]
ALPHAS = ['mixed', 'binary', 'partial', 'any', 'opaque']
STYLES = ['noise', 'blocks2', 'blocks3', 'smooth', 'noise']


def rand_region(rng, W, H, kind):
    if kind == 'full':
        return 0, 0, W, H
    if kind == '1x1':
        return rng.randrange(W), rng.randrange(H), 1, 1
    if kind == 'tl':
        return 0, 0, 1, 1
    if kind == 'br1':
        return W - 1, H - 1, 1, 1
    if kind == '2x3':
        if W < 2 or H < 3:
            return rand_region(rng, W, H, '1x1')
        return rng.randrange(W - 1), rng.randrange(H - 2), 2, 3
    if kind == 'edge':
        w, h = rng.randint(1, W), rng.randint(1, H)
        return W - w, H - h, w, h
    if kind == 'top':
        w = rng.randint(1, W)
        return rng.randint(0, W - w), 0, w, 1
    if kind == 'left':
        h = rng.randint(1, H)
        return 0, rng.randint(0, H - h), 1, h
    w = rng.randint(1, max(1, W * 2 // 3))
    h = rng.randint(1, max(1, H * 2 // 3))
    return rng.randint(0, W - w), rng.randint(0, H - h), w, h


def suite_cases():
    """Yields (Case, build kwargs)."""
    # ---- 1. every format, flat and Adam7
    sizes = [(13, 11), (17, 9), (9, 16), (24, 7), (8, 8), (31, 5), (10, 10), (15, 13), (5, 19)]
    kinds = ['inner', 'edge', 'tl', '2x3', 'top', 'br1', 'left', 'inner', 'full']
    for fi, fk in enumerate(FKEYS):
        for il in (0, 1):
            W, H = sizes[(fi * 2 + il) % len(sizes)]
            hidden = (fi + il) % 3 == 2
            c = Case('fmt_%s_%s' % (fk, 'adam7' if il else 'flat'), fk, W, H, il)
            rng = c.rng
            c.default(in_anim=not hidden, delay=DELAYS[fi % len(DELAYS)],
                      dop=COMBOS[fi % 6][0], bop=COMBOS[fi % 6][1],
                      alpha=rng.choice(['mixed', 'opaque', 'any']), style=STYLES[fi % 5])
            ks = kinds[:] if hidden else kinds[:-1]
            if hidden:
                ks = ['full'] + ks[:-1]
            if il:
                ks.append('1x1')
            for j, kd in enumerate(ks):
                dop, bop = COMBOS[(fi + j + il) % 6]
                c.frame(*rand_region(rng, W, H, kd), delay=rng.choice(DELAYS), dop=dop, bop=bop,
                        alpha=rng.choice(ALPHAS), style=rng.choice(STYLES))
            c.why = ('%s, %s: frames at offsets, canvas edges, 1x1 and 2x3, every dispose/blend '
                     'pair, default image %s' % (c.fmt.desc(), 'Adam7 (each frame interlaced at '
                     'its own size)' if il else 'not interlaced', 'hidden' if hidden else 'shown'))
            yield c, dict(plays=fi % 3)

    # ---- 2. regions and canvas sizes
    c = Case('region_offsets', 'rgba8', 24, 18)
    c.default(alpha='opaque', style='smooth')
    for (x, y, w, h) in [(3, 2, 5, 4), (10, 7, 9, 6), (1, 12, 20, 5), (17, 1, 6, 15), (7, 7, 1, 1)]:
        c.frame(x, y, w, h, dop=0, bop=0, alpha='opaque', style='blocks2')
    c.why = 'opaque frames at assorted offsets over an opaque default image'
    yield c, {}
    c = Case('region_edges', 'rgba8', 20, 15)
    c.default(alpha='opaque', style='smooth')
    for (x, y, w, h) in [(14, 0, 6, 15), (0, 11, 20, 4), (0, 0, 3, 15), (0, 0, 20, 2),
                         (12, 9, 8, 6), (19, 0, 1, 15), (0, 14, 20, 1)]:
        c.frame(x, y, w, h, dop=1, bop=1, alpha='mixed')
    c.why = 'frames touching each canvas edge and corner, dispose background, blend over'
    yield c, {}
    c = Case('region_1x1_corners', 'rgba8', 9, 7)
    c.default(alpha='opaque')
    for (x, y) in [(0, 0), (8, 0), (0, 6), (8, 6), (4, 3)]:
        c.frame(x, y, 1, 1, dop=0, bop=0, alpha='opaque')
    c.why = '1x1 frames in the four corners and the centre'
    yield c, {}
    c = Case('region_full_fdat', 'rgb8', 12, 10)
    c.default(in_anim=False, alpha='opaque')
    for i in range(4):
        c.frame(0, 0, 12, 10, dop=i % 3, bop=0, style='blocks2')
    c.why = 'default image hidden; every fdAT frame covers the whole canvas'
    yield c, {}
    for (W, H, fk) in [(1, 1, 'rgba8'), (1, 1, 'p1'), (1, 37, 'g4'), (41, 1, 'rgb16'), (2, 2, 'ga8'),
                       (3, 1, 'p2t'), (1, 3, 'g16t'), (5, 3, 'rgba16'), (7, 7, 'p8t'), (2, 9, 'g2')]:
        for il in ((0, 1) if W * H <= 9 else (0,)):
            c = Case('tiny_%dx%d_%s%s' % (W, H, fk, '_adam7' if il else ''), fk, W, H, il)
            rng = c.rng
            c.default(in_anim=rng.random() < 0.6, alpha='mixed')
            for j in range(rng.randint(3, 7)):
                dop, bop = COMBOS[rng.randrange(6)]
                c.frame(*rand_region(rng, W, H, rng.choice(kinds)), delay=rng.choice(DELAYS),
                        dop=dop, bop=bop, alpha=rng.choice(ALPHAS))
            c.why = 'small %dx%d canvas (%s)%s' % (W, H, c.fmt.desc(), ', Adam7' if il else '')
            yield c, {}
    c = Case('many_60_rgba8', 'rgba8', 32, 24)
    c.default(in_anim=True, alpha='opaque', style='smooth', delay=(1, 60))
    for k in range(59):
        w, h = 4 + k % 7, 3 + k % 5
        x, y = (k * 3) % (32 - w + 1), (k * 2) % (24 - h + 1)
        c.frame(x, y, w, h, delay=(1, 60), dop=(0, 1, 2)[k % 3], bop=(k // 3) % 2,
                alpha='mixed', style='blocks2')
    c.why = '60 frames (default image + 59), 1/60 s each, small moving regions'
    yield c, {}
    c = Case('many_48_p4t_adam7', 'p4t', 20, 20, 1)
    c.default(in_anim=False, alpha='opaque')
    for k in range(48):
        c.frame(*rand_region(c.rng, 20, 20, kinds[k % len(kinds)]), delay=(k % 5 + 1, 50),
                dop=(k // 2) % 3, bop=k % 2, alpha='mixed')
    c.why = '48 fdAT frames, palette 4-bit + tRNS, Adam7, default image hidden'
    yield c, {}
    c = Case('large_640x480_rgba8', 'rgba8', 640, 480)
    c.default(alpha='opaque', style='smooth', delay=(1, 5))
    c.frame(160, 120, 320, 240, delay=(1, 5), dop=1, bop=1, alpha='mixed', style='blocks8')
    c.frame(0, 479, 640, 1, delay=(1, 5), dop=0, bop=0, alpha='any')
    c.frame(639, 0, 1, 480, delay=(1, 5), dop=2, bop=0, alpha='any')
    c.frame(440, 280, 200, 200, delay=(1, 5), dop=2, bop=1, alpha='mixed', style='smooth')
    c.frame(0, 0, 1, 1, delay=(1, 5), dop=0, bop=0, alpha='opaque')
    c.frame(0, 0, 640, 480, delay=(1, 5), dop=1, bop=0, alpha='binary', style='smooth')
    c.frame(300, 200, 64, 48, delay=(1, 2), dop=0, bop=1, alpha='partial', style='blocks4')
    c.why = 'large 640x480 canvas, 8 frames incl. whole-canvas, 1-pixel edge strips, 1x1'
    yield c, dict(plays=1)
    c = Case('medium_256x192_p8t_adam7', 'p8t', 256, 192, 1)
    c.default(alpha='mixed', style='smooth')
    c.frame(32, 16, 160, 120, dop=0, bop=1, alpha='mixed', style='blocks4')
    c.frame(100, 100, 156, 92, dop=2, bop=1, alpha='partial', style='smooth')
    c.frame(0, 0, 256, 192, dop=1, bop=0, alpha='binary', style='blocks8')
    c.why = '256x192 palette + tRNS, Adam7, large regions'
    yield c, {}

    # ---- 3. dispose x blend
    for fk in ('rgba8', 'p8t', 'ga16'):
        for dop, bop in COMBOS:
            c = Case('ops_%d%d_%s' % (dop, bop, fk), fk, 20, 16)
            rng = c.rng
            hidden = fk != 'rgba8'
            c.default(in_anim=not hidden, alpha='opaque' if not hidden else 'mixed',
                      style='smooth', dop=0, bop=0)
            for (x, y, w, h) in [(2, 2, 10, 8), (6, 5, 10, 8), (9, 7, 11, 9), (0, 0, 8, 16),
                                 (4, 3, 12, 10)]:
                c.frame(x, y, w, h, dop=dop, bop=bop, alpha='mixed',
                        style=rng.choice(['noise', 'blocks2']))
            c.why = ('every frame dispose_op %d (%s), blend_op %d (%s), overlapping regions, %s, '
                     'default image %s' % (dop, ('none', 'background', 'previous')[dop], bop,
                                           ('source', 'over')[bop], c.fmt.desc(),
                                           'hidden' if hidden else 'shown'))
            yield c, {}
    c = Case('prev_consecutive', 'rgba8', 16, 16)
    c.default(alpha='opaque', style='smooth')
    for (x, y, w, h, dop) in [(2, 2, 8, 8, 2), (5, 5, 8, 8, 2), (1, 6, 10, 6, 2), (0, 0, 16, 4, 0),
                              (3, 3, 10, 10, 2), (6, 0, 4, 16, 2), (2, 9, 12, 5, 1)]:
        c.frame(x, y, w, h, dop=dop, bop=1, alpha='mixed')
    c.why = 'three, then two, consecutive dispose previous over overlapping regions'
    yield c, {}
    c = Case('prev_mixed_chain', 'p4t', 14, 12)
    c.default(in_anim=False, alpha='mixed')
    for j, dop in enumerate([1, 2, 2, 0, 2, 1, 2, 0]):
        c.frame(*rand_region(c.rng, 14, 12, 'inner'), dop=dop, bop=j % 2, alpha='mixed')
    c.why = 'dispose chain background, previous, previous, none, previous, background, ...'
    yield c, {}
    c = Case('prev_after_partial', 'rgba8', 12, 12)
    c.default(in_anim=False)
    c.frame(0, 0, 12, 12, dop=0, bop=0, alpha='partial')
    c.frame(2, 2, 8, 8, dop=0, bop=1, alpha='partial')
    c.frame(4, 0, 6, 12, dop=2, bop=0, alpha='opaque')
    c.frame(0, 4, 12, 4, dop=2, bop=0, alpha='binary')
    c.frame(1, 1, 10, 10, dop=0, bop=1, alpha='mixed')
    c.why = 'over-partial pixels saved and restored by dispose previous'
    yield c, {}
    c = Case('first_dispose_prev_shown', 'rgba8', 10, 8)
    c.default(in_anim=True, dop=2, bop=0, alpha='mixed')
    c.frame(2, 2, 5, 4, dop=0, bop=1, alpha='mixed')
    c.frame(0, 0, 3, 3, dop=0, bop=1, alpha='mixed')
    c.why = 'default image is frame 0 with dispose previous, treated as background'
    yield c, {}
    c = Case('first_dispose_prev_hidden', 'rgba8', 10, 8)
    c.default(in_anim=False, alpha='opaque')
    c.frame(1, 1, 6, 5, dop=2, bop=1, alpha='mixed')
    c.frame(3, 2, 6, 6, dop=2, bop=1, alpha='mixed')
    c.frame(0, 0, 10, 8, dop=0, bop=1, alpha='partial')
    c.why = 'first fdAT frame (default hidden) has dispose previous -> background'
    yield c, {}
    c = Case('first_dispose_bg_hidden', 'g8t', 10, 8)
    c.default(in_anim=False)
    c.frame(2, 1, 6, 6, dop=1, bop=0)
    c.frame(0, 3, 10, 3, dop=0, bop=1)
    c.why = 'first frame dispose background, then grey tRNS frame blended over'
    yield c, {}
    for fk in ('rgba8', 'ga8', 'rgba16', 'ga16', 'p8t', 'p2t'):
        c = Case('over_partial_%s' % fk, fk, 16, 12)
        c.default(in_anim=False, alpha='partial')
        c.frame(0, 0, 16, 12, dop=0, bop=0, alpha='partial')
        c.frame(3, 2, 10, 8, dop=0, bop=1, alpha='partial')
        c.frame(1, 1, 14, 10, dop=0, bop=1, alpha='mixed')
        c.frame(5, 0, 6, 12, dop=1, bop=1, alpha='partial')
        c.why = 'over blends of partial alpha onto partial alpha (%s); fmask 2 there' % c.fmt.desc()
        yield c, {}
    c = Case('over_onto_opaque', 'rgba8', 16, 16)
    c.default(alpha='opaque', style='smooth')
    c.frame(0, 0, 16, 16, dop=0, bop=1, alpha='partial')
    c.frame(4, 4, 8, 8, dop=0, bop=1, alpha='any')
    c.why = 'partial alpha over opaque pixels: 13.16 formula, exact with +0.5 rounding'
    yield c, {}
    c = Case('source_alpha0', 'rgba8', 12, 12)
    c.default(alpha='opaque')
    c.frame(2, 2, 8, 8, dop=0, bop=0, alpha='binary')
    c.frame(0, 0, 6, 6, dop=0, bop=0, alpha='mixed')
    c.why = 'blend source writes transparent pixels over opaque ones (alpha replaced too)'
    yield c, {}
    c = Case('over_alpha0_keeps', 'rgba16', 12, 12)
    c.default(alpha='opaque')
    c.frame(1, 1, 10, 10, dop=0, bop=1, alpha='binary')
    c.frame(0, 0, 12, 12, dop=0, bop=1, alpha='mixed')
    c.why = '16-bit alpha near 0 or 65535 scales to 0/255; alpha 0 over keeps the buffer'
    yield c, {}
    for fk in ('g16t', 'rgb16t', 'rgb8t', 'g1t'):
        c = Case('trns_over_%s' % fk, fk, 14, 10)
        c.default(alpha='any')
        c.frame(2, 1, 10, 8, dop=0, bop=1, alpha='any')
        c.frame(0, 0, 14, 10, dop=1, bop=1, alpha='any')
        c.frame(3, 3, 8, 5, dop=0, bop=0, alpha='any')
        c.why = ('%s: key colour exactly (values one off stay opaque) is transparent, so over '
                 'leaves those pixels' % c.fmt.desc())
        yield c, {}

    # ---- 4. delays and plays
    for nm, dl in [('den0', [(5, 0), (1, 0), (37, 0)]), ('num0', [(0, 100), (0, 1), (0, 0)]),
                   ('third', [(1, 3), (2, 3), (4, 3)]),
                   ('long', [(65535, 1), (65535, 2), (3000, 100)]),
                   ('ntsc', [(1001, 30000), (1001, 24000), (1001, 60000)]),
                   ('odd', [(7, 9), (1, 7), (65535, 65535), (1, 65535), (3, 65535)])]:
        c = Case('delay_%s' % nm, 'rgba8', 8, 8)
        c.default(delay=dl[0], alpha='opaque')
        for d in dl[1:]:
            c.frame(*rand_region(c.rng, 8, 8, 'inner'), delay=d, dop=0, bop=0, alpha='opaque')
        c.frame(0, 0, 8, 8, delay=(1, 10), alpha='opaque')
        c.why = 'delays %s -> %s ms' % (', '.join('%d/%d' % d for d in dl),
                                         ', '.join(str(delay_ms(*d)) for d in dl))
        yield c, {}
    for plays in (0, 1, 2, 10, 4294967295):
        c = Case('plays_%d' % plays, 'p4', 10, 10)
        c.default(alpha='opaque', delay=(1, 4))
        for j in range(3):
            c.frame(*rand_region(c.rng, 10, 10, 'inner'), delay=(1, 4), dop=1, bop=0)
        c.why = 'num_plays %d (%s); sidecar holds one play' % (
            plays, 'loop forever' if plays == 0 else 'then rest on the last frame')
        yield c, dict(plays=plays, features=['num_plays_%d' % plays])

    # ---- 5. chunk layout
    c = Case('chunks_idat_split', 'rgb8', 16, 12)
    c.default(alpha='opaque')
    c.frame(2, 2, 10, 8)
    yield c, dict(idat_split='z7', why='IDAT split over 7 chunks with zero-length IDATs between')
    c = Case('chunks_idat_1byte', 'p8', 10, 6)
    c.default(alpha='opaque')
    c.frame(1, 1, 8, 4)
    yield c, dict(idat_split='bytes', why='IDAT data in 1-byte chunks')
    c = Case('chunks_fdat_split', 'rgba8', 16, 12)
    c.default(in_anim=False)
    c.frame(0, 0, 16, 12, split='z5')
    c.frame(3, 3, 9, 7, split=3)
    c.frame(1, 0, 15, 12, split='z1', bop=1)
    c.why = 'fdAT split over several chunks, fdATs with zero-length frame_data among them'
    yield c, {}
    c = Case('chunks_fdat_1byte', 'g16', 9, 5, 1)
    c.default(alpha='opaque')
    c.frame(1, 1, 7, 3, split='bytes')
    c.frame(0, 0, 9, 5, split='bytes', dop=1)
    c.why = 'fdAT frame data in 1-byte chunks (Adam7)'
    yield c, {}
    c = Case('chunks_text_between', 'rgba8', 12, 10)
    c.default(alpha='opaque')
    c.frame(1, 1, 6, 6, pre=[text_chunk('before fcTL 1')], mid=[text_chunk('between fcTL and fdAT')])
    c.frame(5, 3, 7, 7, pre=[text_chunk('before fcTL 2')], bop=1)
    c.why = 'tEXt chunks before IDAT, between frames, between fcTL and fdAT and before IEND'
    yield c, dict(pre_idat=[text_chunk('before IDAT')], tail=[text_chunk('before IEND')],
                  features=['ancillary_between_frames'])
    c = Case('chunks_unknown_ancillary', 'p4', 12, 10)
    c.default(alpha='opaque')
    c.frame(2, 2, 8, 6, mid=[(b'prVt', b'private ancillary chunk')])
    c.frame(0, 0, 4, 10, pre=[(b'prVt', b'')])
    c.why = 'unknown private ancillary chunk (prVt) between frames: "never an error"'
    yield c, dict(features=['unknown_ancillary'])
    c = Case('chunks_actl_after_trns', 'p2t', 11, 9)
    c.default()
    c.frame(1, 2, 9, 5, bop=1)
    yield c, dict(actl_pos='plte', why='acTL after PLTE and tRNS (still before IDAT)')
    c = Case('chunks_fctl_text_idat', 'g8', 10, 10)
    c.default(alpha='opaque')
    c.frame(2, 2, 6, 6)
    def mv_text(ch):
        i = next(i for i, r in enumerate(ch) if r['t'] == b'IDAT')
        ch.insert(i, dict(t=b'tEXt', d=b'Comment\x00between default fcTL and IDAT'))
        return ch
    yield c, dict(reorder=mv_text, why='tEXt between the default image fcTL and IDAT')
    c = Case('chunks_level0', 'rgba8', 14, 10)
    c.default(alpha='mixed')
    c.frame(1, 1, 12, 8, level=0)
    c.frame(0, 0, 14, 10, level=9, bop=1)
    c.level = 0
    c.why = 'zlib level 0 (stored deflate blocks) and level 9'
    yield c, {}
    c = Case('chunks_window512', 'rgb16', 40, 20)
    c.wbits = 9
    c.default(alpha='opaque')
    c.frame(0, 0, 40, 20, style='blocks2')
    c.frame(5, 5, 30, 10, bop=1)
    c.why = 'zlib streams with a 512-byte window (CINFO 1)'
    yield c, {}
    for ft in range(5):
        c = Case('filter_%d' % ft, 'rgba8' if ft % 2 else 'g4', 13, 7, ft % 2)
        c.dftype = ft
        c.default(alpha='mixed')
        c.frame(1, 1, 11, 5, ftype=ft)
        c.frame(0, 2, 13, 5, ftype=ft, bop=1)
        c.why = 'every row of every frame uses filter type %d' % ft
        yield c, dict(features=['filter_%d' % ft])

    # ---- 6. default image, num_frames 1, plain PNGs
    c = Case('default_hidden_distinct', 'rgba8', 16, 12)
    c.default(in_anim=False, alpha='opaque', style='smooth')
    c.frame(0, 0, 16, 12, alpha='mixed', style='blocks3')
    c.frame(4, 2, 8, 8, bop=1)
    c.why = 'default image (opaque) is not part of the animation; frames start transparent'
    yield c, {}
    c = Case('default_hidden_partial_first', 'p8', 16, 12)
    c.default(in_anim=False, alpha='opaque')
    c.frame(4, 3, 6, 5)
    c.frame(0, 0, 3, 3)
    c.why = 'hidden default; first frame covers part of the canvas, the rest stays transparent'
    yield c, {}
    c = Case('default_shown_over', 'ga8', 12, 9)
    c.default(in_anim=True, bop=1, alpha='mixed')
    c.frame(2, 2, 8, 5, bop=1)
    c.why = 'default image frame with blend over (same as source on the cleared buffer)'
    yield c, {}
    c = Case('nf1_shown', 'rgba8', 10, 8)
    c.default(in_anim=True, delay=(3, 2), alpha='mixed')
    yield c, dict(why='num_frames 1: the default image is the single frame')
    c = Case('nf1_hidden', 'rgb8', 10, 8)
    c.default(in_anim=False, alpha='opaque')
    c.frame(2, 1, 6, 6, delay=(1, 1))
    yield c, dict(why='num_frames 1, default image hidden: the only frame is the fdAT one '
                      '(6x6 at 2,1 on a transparent canvas)')
    c = Case('nf1_hidden_adam7', 'p1t', 7, 5, 1)
    c.default(in_anim=False)
    c.frame(0, 0, 7, 5)
    yield c, dict(why='num_frames 1, hidden default, palette 1-bit + tRNS, Adam7')
    for fk, il in (('rgba8', 0), ('p4t', 1), ('g16t', 0), ('rgb16', 1)):
        c = Case('plain_%s%s' % (fk, '_adam7' if il else ''), fk, 15, 11, il)
        c.default(alpha='mixed')
        yield c, dict(actl_pos='none', why='plain PNG (no acTL): static image')
    c = Case('fctl_without_actl', 'rgba8', 12, 10)
    c.default(in_anim=False, alpha='opaque')
    c.frame(0, 0, 12, 10)
    c.frame(2, 2, 6, 6)
    yield c, dict(actl_pos='none', why='fcTL/fdAT but no acTL: not an APNG (4.9), show the '
                                       'static image; the chunks are ancillary and ignored')
    c = Case('actl_after_idat', 'rgba8', 12, 10)
    c.default(in_anim=False, alpha='opaque')
    c.frame(0, 0, 12, 10)
    c.frame(2, 2, 6, 6)
    yield c, dict(actl_pos='after_idat', why='acTL after IDAT: "To be recognized as an APNG, an '
                  'acTL chunk must appear ... before any IDAT", so a plain PNG: static')

    # ---- 7. broken files: spec 13.1 -> show the static image
    def anim(name, fk='rgba8', hidden=False, n=4, W=12, H=10, split=1, il=0):
        c = Case(name, fk, W, H, il)
        c.default(in_anim=not hidden, alpha='opaque', style='smooth')
        for j in range(n):
            c.frame(*rand_region(c.rng, W, H, 'inner'), dop=j % 3, bop=j % 2,
                    split=split if j == 1 else 1)
        return c
    ERR = ('; spec 13.1: discard the frames, "revert to displaying the static image" -> expect '
           'the default image only')

    def seqmut(fn):
        return lambda ch: fn([r for r in ch if r['t'] in (b'fcTL', b'fdAT')])

    c = anim('bad_seq_swapped_chunks', split=2)
    def swap_fdat(ch):
        idx = [i for i, r in enumerate(ch) if r['t'] == b'fdAT' and r.get('fi') == 1]
        ch[idx[0]], ch[idx[1]] = ch[idx[1]], ch[idx[0]]
    yield c, dict(mutate=swap_fdat, error='seq', why='two fdAT chunks of frame 2 swapped (sequence '
                  'numbers out of order); "Decoders shall treat out-of-order APNG chunks as an '
                  'error"' + ERR)
    c = anim('bad_seq_gap')
    def gap(rs):
        for r in rs[3:]:
            r['seq'] += 1
    yield c, dict(mutate=seqmut(gap), error='seq', why='sequence number skips one ("no gaps")' + ERR)
    c = anim('bad_seq_dup', split=2)
    def dup(rs):
        for r in rs[4:]:
            r['seq'] -= 1
    yield c, dict(mutate=seqmut(dup), error='seq', why='a sequence number used twice ("no '
                  'duplicates")' + ERR)
    c = anim('bad_seq_start1', hidden=True)
    def start1(rs):
        for r in rs:
            r['seq'] += 1
    yield c, dict(mutate=seqmut(start1), error='seq', why='first fcTL has sequence number 1 '
                  '("shall contain sequence number 0")' + ERR)
    c = anim('bad_seq_frames_swapped')
    def fswap(rs):
        a, b = rs[3], rs[5]
        a['seq'], b['seq'] = b['seq'], a['seq']
    yield c, dict(mutate=seqmut(fswap), error='seq', why='sequence numbers of two chunks of '
                  'different frames exchanged' + ERR)
    c = anim('bad_region_x')
    def rx(ch):
        r = [r for r in ch if r['t'] == b'fcTL' and r['fi'] == 2][0]
        r['f'] = dict(r['f'], x=12 - r['f']['w'] + 1)
    yield c, dict(mutate=rx, error='region', why='frame 3 region one pixel past the right edge '
                  '("x_offset plus width must not be greater than the IHDR width")' + ERR)
    c = anim('bad_region_y', hidden=True)
    def ry(ch):
        r = [r for r in ch if r['t'] == b'fcTL' and r['fi'] == 1][0]
        r['f'] = dict(r['f'], y=10 - r['f']['h'] + 1)
    yield c, dict(mutate=ry, error='region', why='frame 2 region one pixel past the bottom' + ERR)
    c = anim('bad_region_wrap')
    def rw(ch):
        r = [r for r in ch if r['t'] == b'fcTL' and r['fi'] == 1][0]
        r['f'] = dict(r['f'], x=0x100000000 - r['f']['w'] + 1)
    yield c, dict(mutate=rw, error='region', why='x_offset near 2^32 so x_offset+width wraps to 1 '
                  'in 32-bit arithmetic; the region is outside the canvas' + ERR)
    c = anim('bad_region_w0')
    def w0(ch):
        r = [r for r in ch if r['t'] == b'fcTL' and r['fi'] == 1][0]
        r['f'] = dict(r['f'], w=0)
    yield c, dict(mutate=w0, error='region', why='fcTL width 0 ("must be greater than zero")' + ERR)
    c = anim('bad_num_frames_more', hidden=True)
    yield c, dict(num_frames=5, error='num_frames', why='acTL num_frames 5, only 4 frames: "If this '
                  'value does not equal the actual number of frames it should be treated as an '
                  'error"' + ERR + ' (a streaming decoder may show the 4 frames first)')
    c = anim('bad_num_frames_less')
    yield c, dict(num_frames=4, error='num_frames', why='acTL num_frames 4, 5 frames present' + ERR)
    c = anim('bad_num_frames_zero', hidden=True)
    yield c, dict(num_frames=0, error='num_frames', why='acTL num_frames 0 ("0 is not a valid '
                  'value")' + ERR)
    c = anim('bad_data_short')
    c.frames[2]['short'] = 5
    yield c, dict(error='data', why='frame 3 fdAT data inflates to 5 bytes fewer than the frame '
                  'needs (not "the complete pixel data")' + ERR)
    c = anim('bad_data_zcut', fk='p8', il=1)
    c.frames[1]['zcut'] = 6
    yield c, dict(error='data', why='frame 2 zlib stream cut short (ends inside the stream)' + ERR)
    c = anim('bad_default_fctl_offset')
    def dfo(ch):
        r = [r for r in ch if r['t'] == b'fcTL' and r['fi'] == -1][0]
        r['f'] = dict(r['f'], x=1, w=11)
    yield c, dict(mutate=dfo, error='default_fctl', why='default-image fcTL with x_offset 1 ("must '
                  'be 0") and width 11 (must equal IHDR width)' + ERR)
    c = anim('bad_default_fctl_size')
    def dfs(ch):
        r = [r for r in ch if r['t'] == b'fcTL' and r['fi'] == -1][0]
        r['f'] = dict(r['f'], h=9)
    yield c, dict(mutate=dfs, error='default_fctl', why='default-image fcTL height 9, IHDR 10' + ERR)
    c = anim('bad_two_fctl_before_idat')
    def two(ch):
        i = next(i for i, r in enumerate(ch) if r['t'] == b'fcTL' and r['fi'] == 0)
        r = ch.pop(i)
        j = next(j for j, q in enumerate(ch) if q['t'] == b'IDAT')
        ch.insert(j, r)
        return ch
    yield c, dict(reorder=two, error='order', why='a second fcTL before IDAT ("One may occur before '
                  'IDAT; all others shall be after IDAT"), out-of-order chunk' + ERR)
    c = anim('bad_fdat_before_idat', hidden=True)
    def fbi(ch):
        i = next(i for i, r in enumerate(ch) if r['t'] == b'fdAT')
        r = ch.pop(i)
        j = next(j for j, q in enumerate(ch) if q['t'] == b'IDAT')
        ch.insert(j, r)
        return ch
    yield c, dict(reorder=fbi, error='order', why='an fdAT before IDAT (fdAT: "After IDAT")' + ERR)
    c = anim('bad_fdat_before_fctl', hidden=True)
    def fbf(ch):
        i = next(i for i, r in enumerate(ch) if r['t'] == b'fdAT')
        r = ch.pop(i)
        j = next(j for j, q in enumerate(ch) if q['t'] == b'fcTL')
        ch.insert(j, r)
        return ch
    yield c, dict(reorder=fbf, error='order', why='first frame\'s fdAT placed before its fcTL '
                  '(sequence 0 is then an fdAT)' + ERR)
    c = anim('bad_missing_fdat')
    def mfd(ch):
        return [r for r in ch if not (r['t'] == b'fdAT' and r.get('fi') == 2)]
    yield c, dict(reorder=mfd, error='missing_fdat', why='frame 4 has an fcTL but no fdAT ("At least '
                  'one fdAT chunk is required for each frame")' + ERR)
    c = anim('bad_dispose_op')
    def bdo(ch):
        r = [r for r in ch if r['t'] == b'fcTL' and r['fi'] == 1][0]
        r['f'] = dict(r['f'], dop=3)
    yield c, dict(mutate=bdo, error='bad_op', why='dispose_op 3 (only 0-2 are defined; treated '
                  'as an error here, the spec does not say)' + ERR)
    c = anim('bad_blend_op', hidden=True)
    def bbo(ch):
        r = [r for r in ch if r['t'] == b'fcTL' and r['fi'] == 2][0]
        r['f'] = dict(r['f'], bop=2)
    yield c, dict(mutate=bbo, error='bad_op', why='blend_op 2 (only 0-1 are defined; treated '
                  'as an error here)' + ERR)
    c = anim('bad_crc_fdat')
    def bcrc(ch):
        [r for r in ch if r['t'] == b'fdAT' and r['fi'] == 1][0]['badcrc'] = True
    yield c, dict(mutate=bcrc, error='crc', why='frame 3 fdAT has a wrong CRC ("A CRC mismatch ... '
                  'indicates a corrupted datastream"); the IDAT image is intact' + ERR)
    c = anim('bad_truncated', W=16, H=12)
    yield c, dict(cut=lambda d: d[:len(d) - 22], error='truncated', why='file ends inside the last '
                  'fdAT (no IEND): unexpected end-of-stream' + ERR + '; a streaming decoder may show '
                  'the first frames before it finds the end')

    # ---- 8. random mixtures
    keys = list(FKEYS)
    for n in range(60):
        rng = random.Random(1000 + n)
        fk = keys[n % len(keys)]
        il = rng.random() < 0.5
        W, H = rng.randint(1, 40), rng.randint(1, 40)
        c = Case('mix_%02d_%s%s' % (n, fk, '_adam7' if il else ''), fk, W, H, int(il))
        r2 = c.rng
        c.level = r2.choice([1, 6, 9])
        c.default(in_anim=r2.random() < 0.5, delay=r2.choice(DELAYS),
                  dop=r2.randrange(3), bop=r2.randrange(2),
                  alpha=r2.choice(ALPHAS), style=r2.choice(STYLES))
        for j in range(r2.randint(1, 12)):
            c.frame(*rand_region(r2, W, H, r2.choice(kinds)), delay=r2.choice(DELAYS),
                    dop=r2.randrange(3), bop=r2.randrange(2), alpha=r2.choice(ALPHAS),
                    style=r2.choice(STYLES), split=r2.choice([1, 1, 1, 2, 'z2', 3]),
                    pre=[text_chunk('frame %d' % j)] if r2.random() < 0.2 else ())
        c.why = 'random mixture: %s %dx%d%s, %d frames' % (c.fmt.desc(), W, H,
                                                          ' Adam7' if il else '', len(c.frames))
        yield c, dict(plays=r2.choice([0, 1, 3]), idat_split=r2.choice([1, 1, 2, 'z1']))


def cmd_suite(outdir):
    os.makedirs(outdir, exist_ok=True)
    for f in os.listdir(outdir):
        if f.endswith(('.png', '.frames', '.fmask')) or f == 'cases.json':
            os.remove(os.path.join(outdir, f))
    entries = []
    total = 0
    for c, kw in suite_cases():
        data, frames, entry = c.build(**kw)
        write_case(outdir, data, frames, entry)
        entries.append(entry)
        total += len(data) + sum(4 + len(f[1]) + len(f[2]) for f in frames) + 24
    with open(os.path.join(outdir, 'cases.json'), 'w') as fh:
        json.dump(entries, fh, indent=1)
    names = [e['file'] for e in entries]
    assert len(set(names)) == len(names), 'duplicate names'
    feats = sorted(set(f for e in entries for f in e['features']))
    print('%d files, %.1f MB, %d features' % (len(entries), total / 1e6, len(feats)))
    print(' '.join(feats))


# --------------------------------------------------------------------------
# Separate minimal parser / decoder for "verify" (does not use the code above)

class VBad(Exception):
    pass


def v_chunks(data):
    errs = set()
    if data[:8] != SIG:
        raise VBad('signature')
    pos, out = 8, []
    ended = False
    while pos < len(data):
        if pos + 12 > len(data):
            errs.add('truncated')
            break
        ln = int.from_bytes(data[pos:pos + 4], 'big')
        typ = data[pos + 4:pos + 8]
        if pos + 12 + ln > len(data):
            errs.add('truncated')
            break
        body = data[pos + 8:pos + 8 + ln]
        crc = int.from_bytes(data[pos + 8 + ln:pos + 12 + ln], 'big')
        if zlib.crc32(data[pos + 4:pos + 8 + ln]) & 0xffffffff != crc:
            if typ[0] & 32 == 0:
                raise VBad('crc in critical chunk %r' % typ)
            errs.add('crc')
        else:
            out.append((typ, body))
        pos += 12 + ln
        if typ == b'IEND':
            ended = True
            break
    if not ended:
        errs.add('truncated')
    return out, errs


def v_rawsize(nch, bd, w, h, il):
    passes = ((0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4),
              (1, 0, 2, 2), (0, 1, 1, 2)) if il else ((0, 0, 1, 1),)
    total = 0
    for x0, y0, dx, dy in passes:
        pw = len(range(x0, w, dx))
        ph = len(range(y0, h, dy))
        if pw and ph:
            total += ph * (1 + (pw * nch * bd + 7) // 8)
    return total


def v_inflate(parts, need):
    d = zlib.decompressobj()
    try:
        raw = d.decompress(b''.join(parts))
    except zlib.error:
        return None
    if not d.eof or len(raw) != need:
        return None
    return raw


def v_decode(hdr, w, h, raw):
    W, H, bd, ct, il, plte, trns = hdr
    nch = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[ct]
    bpp = max(1, nch * bd // 8)
    mx = (1 << bd) - 1
    if bd == 16:
        scale = lambda v: (v * 255 + 32767) // 65535
    else:
        scale = lambda v: v * 255 // mx
    out = bytearray(w * h * 4)
    passes = ((0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4),
              (1, 0, 2, 2), (0, 1, 1, 2)) if il else ((0, 0, 1, 1),)
    pos = 0
    for x0, y0, dx, dy in passes:
        xs = range(x0, w, dx)
        ys = range(y0, h, dy)
        if not xs or not ys:
            continue
        rb = (len(xs) * nch * bd + 7) // 8
        prior = bytearray(rb)
        for y in ys:
            ft = raw[pos]
            cur = bytearray(raw[pos + 1:pos + 1 + rb])
            pos += 1 + rb
            for i in range(rb):
                a = cur[i - bpp] if i >= bpp else 0
                b = prior[i]
                if ft == 1:
                    cur[i] = (cur[i] + a) & 255
                elif ft == 2:
                    cur[i] = (cur[i] + b) & 255
                elif ft == 3:
                    cur[i] = (cur[i] + ((a + b) >> 1)) & 255
                elif ft == 4:
                    c = prior[i - bpp] if i >= bpp else 0
                    p = a + b - c
                    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                    cur[i] = (cur[i] + (a if (pa <= pb and pa <= pc) else (b if pb <= pc else c))) & 255
                elif ft != 0:
                    raise VBad('filter type %d' % ft)
            prior = cur
            # samples
            if bd == 8:
                s = list(cur)
            elif bd == 16:
                s = [(cur[i] << 8) | cur[i + 1] for i in range(0, rb, 2)]
            else:
                s = []
                for byte in cur:
                    for sh in range(8 - bd, -1, -bd):
                        s.append((byte >> sh) & mx)
            for n, x in enumerate(xs):
                px = s[n * nch:(n + 1) * nch]
                o = (y * w + x) * 4
                if ct == 3:
                    if px[0] >= len(plte):
                        raise VBad('palette index')
                    r, g, b = plte[px[0]]
                    a = trns[px[0]] if trns is not None and px[0] < len(trns) else 255
                elif ct == 0:
                    r = g = b = scale(px[0])
                    a = 0 if trns is not None and px[0] == trns[0] else 255
                elif ct == 2:
                    r, g, b = scale(px[0]), scale(px[1]), scale(px[2])
                    a = 0 if trns is not None and tuple(px) == tuple(trns) else 255
                elif ct == 4:
                    r = g = b = scale(px[0])
                    a = scale(px[1])
                else:
                    r, g, b, a = (scale(v) for v in px)
                out[o:o + 4] = bytes((r, g, b, a))
    if pos != len(raw):
        raise VBad('raw size')
    return out


def v_analyse(data):
    chunks, errs = v_chunks(data)
    if not chunks or chunks[0][0] != b'IHDR':
        raise VBad('no IHDR')
    W, H, bd, ct, cm, fm, il = struct.unpack('>IIBBBBB', chunks[0][1])
    types = [t for t, _ in chunks]
    if b'IDAT' not in types:
        raise VBad('no IDAT')
    i0 = types.index(b'IDAT')
    i1 = i0
    while i1 < len(types) and types[i1] == b'IDAT':
        i1 += 1
    if b'IDAT' in types[i1:]:
        raise VBad('IDAT not consecutive')
    plte = trns = None
    for t, b in chunks[:i0]:
        if t == b'PLTE':
            plte = [tuple(b[i:i + 3]) for i in range(0, len(b), 3)]
        elif t == b'tRNS':
            if ct == 3:
                trns = list(b)
            else:
                trns = tuple(int.from_bytes(b[i:i + 2], 'big') for i in range(0, len(b), 2))
    hdr = (W, H, bd, ct, il, plte, trns)
    nch = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[ct]
    raw = v_inflate([b for t, b in chunks[i0:i1]], v_rawsize(nch, bd, W, H, il))
    if raw is None:
        raise VBad('IDAT data size')
    still = v_decode(hdr, W, H, raw)
    actl = [b for t, b in chunks[:i0] if t == b'acTL']
    res = dict(W=W, H=H, still=still, apng=bool(actl), errs=errs, frames=None, hdr=hdr)
    if not actl:
        res['errs'] = set()
        return res
    nf, plays = struct.unpack('>II', actl[0])
    res['nf'], res['plays'] = nf, plays
    frames, seqs = [], []
    cur = None
    seen_idat = False
    nbefore = 0
    for i, (t, b) in enumerate(chunks):
        if t == b'IDAT':
            seen_idat = True
        elif t == b'fcTL':
            if len(b) != 26:
                errs.add('format')
                continue
            seq, w, h, x, y, dn, dd, dop, bop = struct.unpack('>IIIIIHHBB', b)
            seqs.append(seq)
            if not seen_idat:
                nbefore += 1
                if nbefore > 1:
                    errs.add('order')
            cur = dict(w=w, h=h, x=x, y=y, dn=dn, dd=dd, dop=dop, bop=bop, data=[],
                       idat=not seen_idat)
            frames.append(cur)
        elif t == b'fdAT':
            if len(b) < 4:
                errs.add('format')
                continue
            seqs.append(int.from_bytes(b[:4], 'big'))
            if not seen_idat or cur is None or cur['idat']:
                errs.add('order')
            else:
                cur['data'].append(b[4:])
    if seqs != list(range(len(seqs))):
        errs.add('seq')
    if nf == 0 or nf != len(frames):
        errs.add('num_frames')
    for fr in frames:
        w, h, x, y = fr['w'], fr['h'], fr['x'], fr['y']
        okr = w > 0 and h > 0 and x + w <= W and y + h <= H
        if not okr:
            errs.add('region')
        if fr['dop'] > 2 or fr['bop'] > 1:
            errs.add('bad_op')
        if fr['idat']:
            if (x, y, w, h) != (0, 0, W, H):
                errs.add('default_fctl')
            fr['rgba'] = still if okr else None
        elif not fr['data']:
            errs.add('missing_fdat')
        elif okr:
            r = v_inflate(fr['data'], v_rawsize(nch, bd, w, h, il))
            if r is None:
                errs.add('data')
            else:
                fr['rgba'] = v_decode(hdr, w, h, r)
    res['frames'] = frames
    return res


def v_compose(W, H, frames):
    buf = bytearray(W * H * 4)
    out = []
    for n, fr in enumerate(frames):
        x0, y0, w, h, src = fr['x'], fr['y'], fr['w'], fr['h'], fr['rgba']
        dop = 1 if (n == 0 and fr['dop'] == 2) else fr['dop']
        keep = bytes(buf) if dop == 2 else None
        for j in range(h):
            for i in range(w):
                s = (j * w + i) * 4
                d = ((y0 + j) * W + x0 + i) * 4
                sa = src[s + 3]
                if fr['bop'] == 0 or sa == 255:
                    buf[d:d + 4] = src[s:s + 4]
                elif sa:
                    fa, fd = sa / 255.0, buf[d + 3] / 255.0
                    oa = fa + fd * (1 - fa)
                    for c in range(3):
                        buf[d + c] = int(math.floor((src[s + c] * fa + buf[d + c] * fd * (1 - fa))
                                                    / oa + 0.5))
                    buf[d + 3] = int(math.floor(oa * 255 + 0.5))
        dd = fr['dd'] if fr['dd'] else 100
        ms = int(math.floor(fr['dn'] * 1000 / dd + 0.5))
        out.append((ms, bytes(buf)))
        for j in range(h):
            a = ((y0 + j) * W + x0) * 4
            if dop == 1:
                buf[a:a + w * 4] = bytes(w * 4)
            elif dop == 2:
                buf[a:a + w * 4] = keep[a:a + w * 4]
    return out


def v_read_sidecar(path, W, H, rgba):
    with open(path, 'rb') as fh:
        d = fh.read()
    w, h, n = struct.unpack('<3I', d[:12])
    if (w, h) != (W, H):
        raise VBad('%s size' % path)
    per = (4 if rgba else 0) + W * H * (4 if rgba else 1)
    if len(d) != 12 + n * per:
        raise VBad('%s length' % path)
    out = []
    for k in range(n):
        p = 12 + k * per
        if rgba:
            out.append((struct.unpack('<I', d[p:p + 4])[0], d[p + 4:p + per]))
        else:
            out.append(d[p:p + per])
    return out


def cmd_verify(outdir):
    with open(os.path.join(outdir, 'cases.json')) as fh:
        cases = json.load(fh)
    bad = 0
    total = 0
    pngs = sorted(f for f in os.listdir(outdir) if f.endswith('.png'))
    if sorted(c['file'] for c in cases) != pngs:
        print('FAIL: cases.json and the .png files differ')
        bad += 1
    for c in cases:
        name = c['file']
        base = os.path.join(outdir, name[:-4])
        try:
            with open(base + '.png', 'rb') as fh:
                data = fh.read()
            total += len(data) + os.path.getsize(base + '.frames') + os.path.getsize(base + '.fmask')
            res = v_analyse(data)
            W, H = res['W'], res['H']
            if [W, H] != c['canvas']:
                raise VBad('canvas')
            if res['apng'] != c['apng']:
                raise VBad('apng flag')
            errs = res['errs']
            static = (not res['apng']) or bool(errs)
            if static != c['static']:
                raise VBad('static: parser says %s (errors %s)' % (static, sorted(errs)))
            if c['error'] is None and errs:
                raise VBad('unexpected errors %s' % sorted(errs))
            if c['error'] is not None and c['error'] not in errs:
                raise VBad('expected error %s, found %s' % (c['error'], sorted(errs)))
            if res['apng'] and not errs:
                if res['nf'] != c['num_frames'] or res['plays'] != c['num_plays']:
                    raise VBad('acTL')
                if res['frames'][0]['idat'] != c['default_in_animation']:
                    raise VBad('default_in_animation')
                exp = v_compose(W, H, res['frames'])
            else:
                exp = [(0, bytes(res['still']))]
            got = v_read_sidecar(base + '.frames', W, H, True)
            msk = v_read_sidecar(base + '.fmask', W, H, False)
            if len(got) != len(exp) or len(msk) != len(exp) or c['frames'] != len(exp):
                raise VBad('frame count %d/%d/%d vs %d' % (len(got), len(msk), c['frames'], len(exp)))
            if [g[0] for g in got] != [e[0] for e in exp] or c['delays_ms'] != [e[0] for e in exp]:
                raise VBad('delays %s vs %s' % ([g[0] for g in got], [e[0] for e in exp]))
            for k, ((_, g), (_, e), m) in enumerate(zip(got, exp, msk)):
                for p in range(W * H):
                    if g[p * 4 + 3] == 0 and e[p * 4 + 3] == 0:
                        continue
                    tol = m[p]
                    if tol not in (0, 2):
                        raise VBad('mask value')
                    if any(abs(g[p * 4 + i] - e[p * 4 + i]) > tol for i in range(4)):
                        raise VBad('frame %d pixel (%d,%d): sidecar %s, parser %s, mask %d' % (
                            k, p % W, p // W, tuple(g[p * 4:p * 4 + 4]), tuple(e[p * 4:p * 4 + 4]),
                            tol))
        except (VBad, OSError, struct.error, IndexError) as ex:
            print('FAIL %s: %s' % (name, ex))
            bad += 1
    print('%d cases, %d failed, %.1f MB' % (len(cases), bad, total / 1e6))
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser(description='APNG test-suite generator / checker')
    ap.add_argument('mode', choices=['suite', 'verify'])
    ap.add_argument('outdir')
    a = ap.parse_args()
    if a.mode == 'suite':
        cmd_suite(a.outdir)
        return 0
    return cmd_verify(a.outdir)


if __name__ == '__main__':
    sys.exit(main())
