# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""JPEG test encoder for GVG's JPEG decoder: baseline (SOF0) and progressive (SOF2) Huffman JPEG.

Written from ITU-T T.81 | ISO/IEC 10918-1 (FDCT, quantization, Annex K tables, K.2 optimal Huffman tables,
sequential and progressive scans with G.1.2 EOB runs and successive approximation), ITU-T T.871 (JFIF APP0,
YCbCr conversion) and the TIFF/Exif IFD layout. Standard library only; nothing here comes from another codec.

Commands
  suite OUTDIR [--seed N]          write the whole test suite, OUTDIR\\cases.json and the sources in OUTDIR\\src
  encode IN.raw OUT.jpg [options]  encode one raw image (writes OUT.coef next to OUT.jpg); --help lists options
  gen W H OUT.raw [--seed N] [--pattern mix|smooth|flat|noise|runs|huff]   write a synthetic raw image
  verify PATH...                   entropy-decode JPEGs with the decoder below and compare them with their .coef
                                   (a directory with cases.json also checks groups and Exif orientations)

Raw image: u32 W, u32 H (little-endian), then W*H*3 bytes R,G,B, row by row from the top.

Coefficient sidecar NAME.coef, all little-endian:
  'JCOF', u16 component count, then for each component in frame order: u16 bw, u16 bh, then bw*bh blocks row by
  row, each 64 int16 quantized coefficients (not multiplied by the table) in natural row-major order (index
  v*8+u, v the vertical frequency), not zigzag. bw = ceil(ceil(W*Hi/Hmax)/8), bh = ceil(ceil(H*Vi/Vmax)/8): the
  component's own blocks. Padding blocks that interleaved MCUs add on the right and bottom are coded in the
  JPEG but not written. A progressive file's sidecar holds the final values, equal to its baseline twin's.
"""
import argparse
import json
import math
import os
import struct
import sys
from array import array
from operator import mul


def cdiv(a, b):
    return -(-a // b)


# ------------------------------------------------------------------------------------------------ tables

def _zigzag():
    """ZZ[k] = natural index (row*8 + column) of zigzag position k (T.81 figure A.6)."""
    order = []
    for s in range(15):
        lo, hi = max(0, s - 7), min(s, 7)
        rows = range(lo, hi + 1) if s & 1 else range(hi, lo - 1, -1)
        order.extend(r * 8 + s - r for r in rows)
    return order


ZZ = _zigzag()

# T.81 tables K.1 and K.2, natural order.
QT_LUMA = (16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55,
           14, 13, 16, 24, 40, 57, 69, 56, 14, 17, 22, 29, 51, 87, 80, 62,
           18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81, 104, 113, 92,
           49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99)
QT_CHROMA = (17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99,
             24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99, 99, 99, 99) + (99,) * 32


def quality_table(base, quality):
    """Scale an Annex K table: quality 50 is the table itself, 100 all ones, linear above 50 and 50/q below."""
    q = min(max(int(quality), 1), 100)
    scale = 5000 // q if q < 50 else 200 - 2 * q
    return [min(max((v * scale + 50) // 100, 1), 255) for v in base]


def _ac_table(bits, head):
    """Annex K.3 AC table: the codes shorter than 16 bits as listed, then every other symbol in ascending order."""
    every = [0x00, 0xF0] + [(r << 4) | s for r in range(16) for s in range(1, 11)]
    assert sum(bits[:15]) == len(head) and sum(bits) == 162
    vals = list(head) + sorted(set(every) - set(head))
    assert sorted(vals) == sorted(every)
    return list(bits), vals


# Table keys: 0..3 DC tables 0..3, 4..7 AC tables 0..3.
STD_TABLES = {
    0: ([0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0], list(range(12))),
    1: ([0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0], list(range(12))),
    4: _ac_table([0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 125],
                 [0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61,
                  0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08, 0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52,
                  0xD1, 0xF0, 0x24, 0x33, 0x62, 0x72, 0x82]),
    5: _ac_table([0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 119],
                 [0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61,
                  0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33,
                  0x52, 0xF0, 0x15, 0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1]),
}


def canonical_codes(bits, vals):
    """Annex C: {symbol: (code, length)} from BITS (counts for lengths 1..16) and HUFFVAL."""
    if sum(bits) != len(vals) or len(set(vals)) != len(vals):
        raise ValueError('BITS and HUFFVAL disagree')
    codes = {}
    code = k = 0
    for length in range(1, 17):
        for _ in range(bits[length - 1]):
            if code >= (1 << length) - 1:      # past the end, or the all-ones code word
                raise ValueError('Huffman table overfull')
            codes[vals[k]] = (code, length)
            code += 1
            k += 1
        code <<= 1
    return codes


def optimal_table(freq):
    """Annex K.2: (BITS, HUFFVAL) from symbol counts {symbol: count}, code lengths at most 16."""
    f = [0] * 257
    for sym, n in freq.items():
        f[sym] = n
    if not any(f):
        f[0] = 1
    f[256] = 1                                  # reserved point, so no code word is all ones (K.2)
    size = [0] * 257
    other = [-1] * 257
    live = [i for i in range(257) if f[i]]
    while len(live) > 1:                        # figure K.1
        live.sort(key=lambda i: (f[i], -i))
        v1, v2 = live[0], live[1]
        del live[1]
        f[v1] += f[v2]
        f[v2] = 0
        size[v1] += 1
        while other[v1] >= 0:
            v1 = other[v1]
            size[v1] += 1
        other[v1] = v2
        size[v2] += 1
        while other[v2] >= 0:
            v2 = other[v2]
            size[v2] += 1
    maxlen = max(size)
    bits = [0] * (max(maxlen, 16) + 1)
    for i in range(257):
        if size[i]:
            bits[size[i]] += 1
    i = maxlen
    while i > 16:                               # figure K.3
        while bits[i] > 0:
            j = i - 2
            while bits[j] == 0:
                j -= 1
            bits[i] -= 2
            bits[i - 1] += 1
            bits[j + 1] += 2
            bits[j] -= 1
        i -= 1
    i = 16
    while bits[i] == 0:
        i -= 1
    bits[i] -= 1                                # drop the reserved point
    vals = sorted((s for s in range(256) if size[s]), key=lambda s: (size[s], s))   # figure K.4
    return bits[1:17], vals


# ------------------------------------------------------------------------------------------------ images

def read_raw(path):
    with open(path, 'rb') as fh:
        data = fh.read()
    w, h = struct.unpack_from('<II', data)
    if len(data) < 8 + w * h * 3 or w < 1 or h < 1 or w > 65535 or h > 65535:
        raise ValueError('%s: not a raw W H RGB image' % path)
    return w, h, bytearray(data[8:8 + w * h * 3])


def write_raw(path, w, h, rgb):
    with open(path, 'wb') as fh:
        fh.write(struct.pack('<II', w, h) + bytes(rgb))


class Rng:
    """xorshift32, so images depend only on the seed."""
    def __init__(self, seed):
        self.s = ((seed * 0x9E3779B1) + 0x6D2B79F5) & 0xFFFFFFFF or 1

    def next(self):
        x = self.s
        x ^= (x << 13) & 0xFFFFFFFF
        x ^= x >> 17
        x ^= (x << 5) & 0xFFFFFFFF
        self.s = x
        return x

    def below(self, n):
        return self.next() % n

    def unit(self):
        return self.next() / 4294967296.0


PATTERNS = ('mix', 'smooth', 'flat', 'noise', 'runs', 'huff')
RUN_GAPS = (1100, 2100, 4200, 8300)            # 'runs': flat blocks between noise blocks (EOB10..EOB13)
# 'huff': symbol counts c[k] = c[k-1] + c[k-2] + 1, which chain without ties (each sum, with K.2's reserved
# count, stays below the next count), so 16 symbols plus EOB need 17-bit codes before K.3
CHAIN = (1, 2, 4, 7, 12, 20, 33, 54, 88, 143, 232, 376, 609, 986, 1596, 2583)


def _grey_block(img, w, h, bx, by, values):
    for j in range(8):
        y = by * 8 + j
        if y >= h:
            break
        for i in range(8):
            x = bx * 8 + i
            if x < w:
                p = (y * w + x) * 3
                img[p:p + 3] = bytes((values[j * 8 + i],)) * 3


def synth(w, h, seed, pattern='mix'):
    """Deterministic RGB test image. mix: gradient background, a flat block, hard-edged circles, a hard diagonal
    edge, fine stripes and a noise patch. smooth: gradient and soft blobs. flat: grey bands 64 rows tall, constant
    within every 8x8 block. noise: random pixels. runs (grey): flat 8x8 blocks with a noise block after 1100,
    2100, 4200 and 8300 of them in raster block order (EOB runs of every length class for one component with
    factors 1x1). huff (grey): blocks holding one AC basis function, sized so that at quality 50 it quantizes to
    +-1 at zigzag position k = 1..16 (symbol (k-1)/1), with CHAIN counts, so the optimal AC table needs more than
    16 bits before the K.3 adjustment; the rest of the blocks are flat."""
    rng = Rng(seed)
    img = bytearray(w * h * 3)
    if pattern == 'runs':
        img[:] = bytes((128,)) * len(img)
        bw = cdiv(w, 8)
        pos = 0
        for gap in RUN_GAPS:
            pos += gap
            if pos // bw * 8 >= h:
                break
            _grey_block(img, w, h, pos % bw, pos // bw, [28 + rng.below(201) for _ in range(64)])
            pos += 1
        return img
    if pattern == 'huff':
        todo = []
        for k, n in zip(range(1, 17), CHAIN):                      # (zigzag position, magnitude category 1)
            todo += [(k, 1)] * n
        bw, bh = cdiv(w, 8), cdiv(h, 8)
        todo += [None] * max(0, bw * bh - len(todo))
        for i in range(len(todo) - 1, 0, -1):                     # deterministic shuffle
            j = rng.below(i + 1)
            todo[i], todo[j] = todo[j], todo[i]
        for n, t in enumerate(todo[:bw * bh]):
            if t is None:
                vals = [128] * 64
            else:
                k, s = t
                z = ZZ[k]
                f = (1 << (s - 1)) * QT_LUMA[z] * (1 if rng.below(2) else -1)
                cu, cv = _COS[z & 7], _COS[z >> 3]
                vals = [int(math.floor(128 + f * cu[x] * cv[y] + 0.5)) for y in range(8) for x in range(8)]
            _grey_block(img, w, h, n % bw, n // bw, vals)
        return img
    if pattern == 'flat':
        base = 60 + rng.below(100)
        for y in range(h):
            v = min(base + (y // 64) * 5, 255)
            img[y * w * 3:(y + 1) * w * 3] = bytes((v,)) * (w * 3)
        return img
    if pattern == 'noise':
        for i in range(len(img)):
            img[i] = rng.below(256)
        return img

    def colour():
        return [rng.below(256) for _ in range(3)]
    c00, c10, c01, c11 = colour(), colour(), colour(), colour()
    m = min(w, h)
    feats = []
    if pattern == 'mix':
        feats.append(('rect', 0, h * 0.1 * rng.unit(), w * (0.15 + 0.2 * rng.unit()), h * (0.6 + 0.4 * rng.unit()),
                      colour()))
        for _ in range(2):
            feats.append(('disc', w * rng.unit(), h * rng.unit(), m * (0.1 + 0.25 * rng.unit()), colour()))
        a = rng.unit() * 2 * math.pi
        feats.append(('edge', w * rng.unit(), h * rng.unit(), math.cos(a), math.sin(a),
                      [rng.below(81) - 40 for _ in range(3)]))
        feats.append(('stripes', w * 0.55, h * 0.05, w * 0.8, h * 0.45, 2 + rng.below(3), colour(), colour()))
        feats.append(('noise', w * 0.6, h * 0.55, w, h, 30 + rng.below(31)))
    elif pattern == 'smooth':
        for _ in range(3):
            sigma = m * (0.15 + 0.3 * rng.unit()) + 0.5
            feats.append(('blob', w * rng.unit(), h * rng.unit(), 1.0 / (2 * sigma * sigma), colour()))
    else:
        raise ValueError('unknown pattern ' + pattern)
    p = 0
    for y in range(h):
        fy = y / (h - 1) if h > 1 else 0.0
        for x in range(w):
            fx = x / (w - 1) if w > 1 else 0.0
            px = [(c00[i] * (1 - fx) + c10[i] * fx) * (1 - fy) + (c01[i] * (1 - fx) + c11[i] * fx) * fy
                  for i in range(3)]
            for ft in feats:
                kind = ft[0]
                if kind == 'rect':
                    if ft[1] <= x < ft[3] and ft[2] <= y < ft[4]:
                        px = list(ft[5])
                elif kind == 'disc':
                    if (x - ft[1]) ** 2 + (y - ft[2]) ** 2 < ft[3] ** 2:
                        px = list(ft[4])
                elif kind == 'edge':
                    if (x - ft[1]) * ft[3] + (y - ft[2]) * ft[4] > 0:
                        px = [px[i] + ft[5][i] for i in range(3)]
                elif kind == 'stripes':
                    if ft[1] <= x < ft[3] and ft[2] <= y < ft[4]:
                        px = list(ft[6] if (x // ft[5]) & 1 else ft[7])
                elif kind == 'noise':
                    if ft[1] <= x < ft[3] and ft[2] <= y < ft[4]:
                        px = [px[i] + rng.below(2 * ft[5] + 1) - ft[5] for i in range(3)]
                elif kind == 'blob':
                    wgt = 0.85 * math.exp(-((x - ft[1]) ** 2 + (y - ft[2]) ** 2) * ft[3])
                    px = [px[i] * (1 - wgt) + ft[4][i] * wgt for i in range(3)]
            for i in range(3):
                v = int(px[i] + 0.5)
                img[p + i] = 0 if v < 0 else 255 if v > 255 else v
            p += 3
    return img


def _clamp8(v):
    v = int(math.floor(v + 0.5))
    return 0 if v < 0 else 255 if v > 255 else v


def to_planes(rgb, ncomp):
    """T.871: Y, Cb, Cr from R, G, B, rounded to the nearest integer and clamped to 0..255."""
    r, g, b = rgb[0::3], rgb[1::3], rgb[2::3]
    y = [_clamp8(0.299 * r[i] + 0.587 * g[i] + 0.114 * b[i]) for i in range(len(r))]
    if ncomp == 1:
        return [y]
    cb = [_clamp8(-0.299 / 1.772 * r[i] - 0.587 / 1.772 * g[i] + 0.5 * b[i] + 128) for i in range(len(r))]
    cr = [_clamp8(0.5 * r[i] - 0.587 / 1.402 * g[i] - 0.114 / 1.402 * b[i] + 128) for i in range(len(r))]
    return [y, cb, cr]


def luma(rgb):
    return to_planes(rgb, 1)[0]


def _axis_weights(n_src, n_dst, full, own):
    """Box filter weights for one axis: destination sample x covers source [x*full/own, (x+1)*full/own); returns
    per destination sample a list of (source index, weight), weights summing to full. Past the edge the last
    source sample repeats."""
    res = []
    for x in range(n_dst):
        a, b = x * full, (x + 1) * full
        lst = []
        for j in range(a // own, (b - 1) // own + 1):
            ov = min(b, (j + 1) * own) - max(a, j * own)
            if ov > 0:
                lst.append((min(j, n_src - 1), ov))
        res.append(lst)
    return res


def downsample(plane, w, h, cw, ch, hmax, hi, vmax, vi):
    """Plain averaging of the samples each component sample covers (any ratio, integer or not)."""
    if hi == hmax and vi == vmax:
        return list(plane)
    wx = _axis_weights(w, cw, hmax, hi)
    wy = _axis_weights(h, ch, vmax, vi)
    rows = []
    for y in range(h):
        row = plane[y * w:(y + 1) * w]
        rows.append([sum(row[i] * k for i, k in lst) for lst in wx])
    den = hmax * vmax
    out = []
    for y in range(ch):
        lst = wy[y]
        for x in range(cw):
            out.append((sum(rows[j][x] * k for j, k in lst) + den // 2) // den)
    return out


# ------------------------------------------------------------------------------------------------ frame

_COS = [[(math.sqrt(0.5) if u == 0 else 1.0) * 0.5 * math.cos((2 * x + 1) * u * math.pi / 16) for x in range(8)]
        for u in range(8)]


def fdct_quant(s, qt):
    """A.3.3 FDCT of 64 level-shifted samples, then B.4 quantization (rounded to nearest, halves away from 0)."""
    t = [[sum(map(mul, s[y:y + 8], cu)) for cu in _COS] for y in range(0, 64, 8)]   # t[y][u]
    out = [0] * 64
    for u in range(8):
        col = [t[y][u] for y in range(8)]
        for v in range(8):
            f = sum(map(mul, col, _COS[v]))
            m = int(abs(f) / qt[v * 8 + u] + 0.5)
            out[v * 8 + u] = m if f >= 0 else -m
    return out


class Comp:
    __slots__ = ('cid', 'h', 'v', 'tq', 'cw', 'ch', 'bw', 'bh', 'gw', 'gh', 'blocks')


class Frame:
    """Geometry (A.1.1, A.2) and the quantized coefficient blocks of every component."""
    def __init__(self, w, h, sampling):
        if not 1 <= len(sampling) <= 4 or any(not (1 <= a <= 4 and 1 <= b <= 4) for a, b in sampling):
            raise ValueError('sampling factors must be 1..4')
        self.w, self.h = w, h
        self.sampling = [tuple(s) for s in sampling]
        self.hmax = max(a for a, b in sampling)
        self.vmax = max(b for a, b in sampling)
        self.mcux = cdiv(w, 8 * self.hmax)
        self.mcuy = cdiv(h, 8 * self.vmax)
        self.comps = []
        for i, (hi, vi) in enumerate(sampling):
            c = Comp()
            c.cid, c.h, c.v, c.tq = i + 1, hi, vi, 0 if i == 0 else 1
            c.cw, c.ch = cdiv(w * hi, self.hmax), cdiv(h * vi, self.vmax)
            c.bw, c.bh = cdiv(c.cw, 8), cdiv(c.ch, 8)
            c.gw, c.gh = self.mcux * hi, self.mcuy * vi      # blocks in the interleaved MCU grid
            c.blocks = None
            self.comps.append(c)
        self.qts = None

    def mcus(self, comps):
        """Coding order of a scan: list of MCUs, each a list of (component index, block index)."""
        if len(comps) == 1:
            c = self.comps[comps[0]]
            ci = comps[0]
            return [[(ci, by * c.gw + bx)] for by in range(c.bh) for bx in range(c.bw)]
        out = []
        for my in range(self.mcuy):
            for mx in range(self.mcux):
                m = []
                for ci in comps:
                    c = self.comps[ci]
                    for v in range(c.v):
                        base = (my * c.v + v) * c.gw + mx * c.h
                        m.extend((ci, base + hh) for hh in range(c.h))
                out.append(m)
        return out

    def interleavable(self, comps):
        return len(comps) <= 4 and sum(self.comps[i].h * self.comps[i].v for i in comps) <= 10


def build_frame(rgb, w, h, sampling, quality):
    fr = Frame(w, h, sampling)
    planes = to_planes(rgb, len(sampling))
    fr.qts = [quality_table(QT_LUMA, quality), quality_table(QT_CHROMA, quality)]
    for ci, c in enumerate(fr.comps):
        plane = downsample(planes[ci], w, h, c.cw, c.ch, fr.hmax, c.h, fr.vmax, c.v)
        qt = fr.qts[c.tq]
        flat = {}
        blocks = []
        for by in range(c.gh):
            ys = [min(by * 8 + j, c.ch - 1) * c.cw for j in range(8)]
            for bx in range(c.gw):
                xs = [min(bx * 8 + i, c.cw - 1) for i in range(8)]
                s = [plane[y + x] - 128 for y in ys for x in xs]
                if min(s) == max(s):
                    b = flat.get(s[0])
                    if b is None:
                        b = flat[s[0]] = fdct_quant(s, qt)
                else:
                    b = fdct_quant(s, qt)
                blocks.append(b)
        c.blocks = blocks
    return fr


def sidecar_bytes(fr):
    out = bytearray(b'JCOF') + struct.pack('<H', len(fr.comps))
    for c in fr.comps:
        out += struct.pack('<HH', c.bw, c.bh)
        a = array('h')
        for by in range(c.bh):
            for bx in range(c.bw):
                a.extend(c.blocks[by * c.gw + bx])
        if sys.byteorder != 'little':
            a.byteswap()
        out += a.tobytes()
    return bytes(out)


# ------------------------------------------------------------------------------------------------ scans

def prog_script(fr, name):
    """Progressive scan scripts: lists of (components, Ss, Se, Ah, Al). Component 0 is Y, 1 Cb, 2 Cr."""
    n = len(fr.comps)
    allc = list(range(n))

    def dc(comps, ah, al):
        comps = [c for c in comps if c < n]
        if not comps:
            return []
        if len(comps) > 1 and fr.interleavable(comps):
            return [(tuple(comps), 0, 0, ah, al)]
        return [((c,), 0, 0, ah, al) for c in comps]

    def ac(c, ss, se, ah, al):
        return [((c,), ss, se, ah, al)] if c < n else []

    Y, CB, CR = 0, 1, 2
    if name == 'std':           # DC Al=1 interleaved, AC bands with one or two bits held back, then refinements
        return (dc(allc, 0, 1) + ac(Y, 1, 5, 0, 2) + ac(CB, 1, 63, 0, 1) + ac(CR, 1, 63, 0, 1) +
                ac(Y, 6, 63, 0, 2) + ac(Y, 1, 63, 2, 1) + dc(allc, 1, 0) + ac(CB, 1, 63, 1, 0) +
                ac(CR, 1, 63, 1, 0) + ac(Y, 1, 63, 1, 0))
    if name == 'spec':          # spectral selection only; Cb and Cr DC interleaved without Y; one-coefficient band
        return (dc([Y], 0, 0) + dc([CB, CR], 0, 0) + ac(Y, 1, 2, 0, 0) + ac(CB, 1, 63, 0, 0) + ac(Y, 3, 3, 0, 0) +
                ac(CR, 1, 20, 0, 0) + ac(Y, 4, 9, 0, 0) + ac(CR, 21, 63, 0, 0) + ac(Y, 10, 63, 0, 0))
    if name == 'deep':          # Al up to 4, three or four refinement passes per coefficient
        s = dc(allc, 0, 3) + ac(Y, 1, 9, 0, 4) + ac(Y, 10, 63, 0, 3) + ac(CB, 1, 63, 0, 3) + ac(CR, 1, 63, 0, 3)
        s += ac(Y, 1, 9, 4, 3)
        s += dc(allc, 3, 2) + ac(Y, 1, 63, 3, 2) + ac(CB, 1, 63, 3, 2) + ac(CR, 1, 63, 3, 2)
        s += dc(allc, 2, 1) + ac(Y, 1, 63, 2, 1) + ac(CB, 1, 63, 2, 1) + ac(CR, 1, 63, 2, 1)
        for c in allc:          # last DC bit one component at a time
            s += dc([c], 1, 0)
        s += ac(Y, 1, 30, 1, 0) + ac(Y, 31, 63, 1, 0) + ac(CB, 1, 1, 1, 0) + ac(CB, 2, 63, 1, 0) + ac(CR, 1, 63, 1, 0)
        return s
    if name == 'bit':           # DC Al=5, AC Al=6, then one bit per scan down to 0
        s = dc(allc, 0, 5)
        for c in allc:
            s += ac(c, 1, 63, 0, 6)
        for b in range(6, 0, -1):
            if b <= 5:
                s += dc(allc, b, b - 1)
            for c in allc:
                s += ac(c, 1, 63, b, b - 1)
        return s
    raise ValueError('unknown scan script ' + name)


SCRIPTS = ('std', 'spec', 'deep', 'bit')


def check_scans(fr, scans, progressive):
    """The constraints of B.2.3 and G.1.1.1 on a scan list, and that every coefficient ends fully coded."""
    state = [[None] * 64 for _ in fr.comps]
    for comps, ss, se, ah, al in scans:
        if len(comps) > 1 and not fr.interleavable(comps):
            raise ValueError('more than 10 blocks per MCU in an interleaved scan')
        if len(set(comps)) != len(comps) or list(comps) != sorted(comps):
            raise ValueError('scan components must be distinct and in frame order')
        if not progressive:
            if (ss, se, ah, al) != (0, 63, 0, 0):
                raise ValueError('sequential scans code 0..63')
        else:
            if ss == 0 and se != 0 or ss > se or se > 63:
                raise ValueError('bad spectral band %d..%d' % (ss, se))
            if ss > 0 and len(comps) != 1:
                raise ValueError('AC scans have one component')
            if al > 13 or ah > 13 or (ah and al != ah - 1):
                raise ValueError('bad successive approximation %d,%d' % (ah, al))
        for ci in comps:
            st = state[ci]
            if ss > 0 and st[0] is None:
                raise ValueError('AC scan before the DC scan of component %d' % ci)
            for k in range(ss, se + 1):
                if (ah == 0 and st[k] is not None) or (ah and st[k] != ah):
                    raise ValueError('coefficient %d of component %d: Ah %d after Al %r' % (k, ci, ah, st[k]))
                st[k] = al
    for ci, st in enumerate(state):
        if any(a != 0 for a in st):
            raise ValueError('component %d not coded down to Al 0' % ci)


def encode_scan(fr, scan, ri, progressive, eob_max=0x7FFF):
    """One scan as tokens: (table key, symbol, extra bits, bit count); key -1 is plain bits, -2 a RSTn marker."""
    comps, ss, se, ah, al = scan
    tok = []
    app = tok.append
    pred = [0] * len(fr.comps)
    if not progressive:
        kind = 'seq'
    elif ss == 0:
        kind = 'dcf' if ah == 0 else 'dcr'
    else:
        kind = 'acf' if ah == 0 else 'acr'
    band = ZZ[ss:se + 1]
    act = 4 + fr.comps[comps[0]].tq
    run = [0, []]               # EOBRUN and the correction bits buffered with it (G.1.2.3)

    def flush_eob():
        n = run[0]
        if n:
            nb = n.bit_length() - 1
            app((act, nb << 4, n & ((1 << nb) - 1), nb))
            for b in run[1]:
                app((-1, 0, b, 1))
            run[0] = 0
            run[1] = []

    for n, mcu in enumerate(fr.mcus(comps)):
        if ri and n and n % ri == 0:
            flush_eob()
            app((-2, (n // ri - 1) & 7, 0, 0))
            pred = [0] * len(fr.comps)
        for ci, bi in mcu:
            c = fr.comps[ci]
            blk = c.blocks[bi]
            if kind == 'seq' or kind == 'dcf':
                v = blk[0] >> al
                d = v - pred[ci]
                pred[ci] = v
                s = (d if d >= 0 else -d).bit_length()
                app((c.tq, s, d if d >= 0 else d + (1 << s) - 1, s))
                if kind == 'dcf':
                    continue
                r = 0
                for z in ZZ[1:]:
                    v = blk[z]
                    if v == 0:
                        r += 1
                        continue
                    while r > 15:
                        app((4 + c.tq, 0xF0, 0, 0))
                        r -= 16
                    s = (v if v > 0 else -v).bit_length()
                    app((4 + c.tq, (r << 4) | s, v if v > 0 else v + (1 << s) - 1, s))
                    r = 0
                if r:
                    app((4 + c.tq, 0x00, 0, 0))
            elif kind == 'dcr':
                app((-1, 0, (blk[0] >> al) & 1, 1))
            elif kind == 'acf':
                r = 0
                for z in band:
                    v = blk[z]
                    t = (v if v >= 0 else -v) >> al
                    if t == 0:
                        r += 1
                        continue
                    flush_eob()
                    while r > 15:
                        app((act, 0xF0, 0, 0))
                        r -= 16
                    s = t.bit_length()
                    app((act, (r << 4) | s, t if v > 0 else (1 << s) - 1 - t, s))
                    r = 0
                if r:
                    run[0] += 1
                    if run[0] == eob_max:
                        flush_eob()
            else:  # acr: G.1.2.3
                tt = [(blk[z] if blk[z] >= 0 else -blk[z]) >> al for z in band]
                eob = -1                    # last coefficient that becomes nonzero in this scan
                for j in range(len(tt) - 1, -1, -1):
                    if tt[j] == 1:
                        eob = j
                        break
                r = 0
                br = []                     # correction bits of coefficients already nonzero, since the last symbol
                for j, t in enumerate(tt):
                    if r > 15 and j <= eob:
                        flush_eob()
                        app((act, 0xF0, 0, 0))
                        r -= 16
                        for b in br:
                            app((-1, 0, b, 1))
                        br = []
                    if t == 0:
                        r += 1
                    elif t > 1:
                        br.append(t & 1)
                    else:
                        flush_eob()
                        app((act, (r << 4) | 1, 1 if blk[band[j]] > 0 else 0, 1))
                        for b in br:
                            app((-1, 0, b, 1))
                        br = []
                        r = 0
                if r or br:
                    run[0] += 1
                    run[1].extend(br)
                    if run[0] == eob_max:
                        flush_eob()
    flush_eob()
    return tok


def emit_tokens(tok, codes):
    """Entropy-coded segment bytes: Huffman codes and extra bits, 0xFF stuffing, 1-bit padding before markers."""
    out = bytearray()
    acc = n = 0
    for t, sym, val, nb in tok:
        if t >= 0:
            c, ln = codes[t][sym]
            acc = (((acc << ln) | c) << nb) | val
            n += ln + nb
        elif t == -1:
            acc = (acc << nb) | val
            n += nb
        else:
            pad = -n & 7
            acc = (acc << pad) | ((1 << pad) - 1)
            n += pad
        while n >= 8:
            n -= 8
            b = (acc >> n) & 0xFF
            out.append(b)
            if b == 0xFF:
                out.append(0)
        acc &= (1 << n) - 1
        if t == -2:
            out += bytes((0xFF, 0xD0 + sym))
    if n:
        pad = 8 - n
        b = ((acc << pad) | ((1 << pad) - 1)) & 0xFF
        out.append(b)
        if b == 0xFF:
            out.append(0)
    return out


# ------------------------------------------------------------------------------------------------ segments

def segment(marker, body):
    return bytes((0xFF, marker)) + struct.pack('>H', len(body) + 2) + bytes(body)


def jfif_segment():
    return segment(0xE0, b'JFIF\x00' + bytes((1, 2, 0)) + struct.pack('>HH', 1, 1) + bytes((0, 0)))


def exif_segment(orientation, order='II', full=True, w=0, h=0):
    """APP1 Exif: TIFF header and IFD0 with Orientation (0x0112, SHORT). full adds ImageDescription,
    X/YResolution, ResolutionUnit, YCbCrPositioning and an Exif IFD (ExifVersion, PixelX/YDimension)."""
    e = '<' if order == 'II' else '>'

    def p16(v):
        return struct.pack(e + 'H', v)

    def p32(v):
        return struct.pack(e + 'I', v)

    def ifd(entries, start):
        entries = sorted(entries)
        data_off = start + 2 + 12 * len(entries) + 4
        head = bytearray(p16(len(entries)))
        data = bytearray()
        for tag, typ, cnt, raw in entries:
            head += p16(tag) + p16(typ) + p32(cnt)
            if len(raw) <= 4:
                head += raw + bytes(4 - len(raw))
            else:
                head += p32(data_off + len(data))
                data += raw
                if len(data) & 1:
                    data.append(0)
        head += p32(0)
        return bytes(head + data)

    tiff = (b'II*\x00' if order == 'II' else b'MM\x00*') + p32(8)
    ent = [(0x0112, 3, 1, p16(orientation))]
    if full:
        desc = b'GVG JPEG decoder test image\x00'
        rat = p32(72) + p32(1)
        ent += [(0x010E, 2, len(desc), desc), (0x011A, 5, 1, rat), (0x011B, 5, 1, rat),
                (0x0128, 3, 1, p16(2)), (0x0213, 3, 1, p16(1)), (0x8769, 4, 1, p32(0))]
        sub_off = 8 + len(ifd(ent, 8))
        ent[-1] = (0x8769, 4, 1, p32(sub_off))
        body = tiff + ifd(ent, 8) + ifd([(0x9000, 7, 4, b'0232'), (0xA002, 4, 1, p32(w)), (0xA003, 4, 1, p32(h))],
                                        sub_off)
    else:
        body = tiff + ifd(ent, 8)
    return segment(0xE1, b'Exif\x00\x00' + body)


def dqt_segment(tables):
    body = bytearray()
    for tq, t in tables:
        body.append(tq)                         # Pq 0: 8-bit entries
        body += bytes(t[z] for z in ZZ)
    return segment(0xDB, body)


def dht_segment(tables):
    body = bytearray()
    for key, (bits, vals) in tables:
        body.append(((0 if key < 4 else 1) << 4) | (key & 3))
        body += bytes(bits) + bytes(vals)
    return segment(0xC4, body)


def sof_segment(fr, progressive):
    body = bytearray((8,)) + struct.pack('>HH', fr.h, fr.w) + bytes((len(fr.comps),))
    for c in fr.comps:
        body += bytes((c.cid, (c.h << 4) | c.v, c.tq))
    return segment(0xC2 if progressive else 0xC0, body)


def sos_segment(fr, scan, progressive):
    comps, ss, se, ah, al = scan
    body = bytearray((len(comps),))
    for ci in comps:
        c = fr.comps[ci]
        if not progressive:
            td, ta = c.tq, c.tq
        elif ss == 0:
            td, ta = (c.tq if ah == 0 else 0), 0
        else:
            td, ta = 0, c.tq
        body += bytes((c.cid, (td << 4) | ta))
    body += bytes((ss, se, (ah << 4) | al))
    return segment(0xDA, body)


# ------------------------------------------------------------------------------------------------ encoder

class Opts:
    """mode: base (one interleaved scan), nint (one scan per component, still SOF0) or prog (SOF2, script).
    huff: k (Annex K.3 tables) or opt (K.2 tables from each scan's statistics); default k for SOF0, opt for
    SOF2. With k in a progressive file, EOB runs are limited to 1 (the K.3 AC tables have no EOBn, n > 0)."""
    def __init__(self, **kw):
        self.sampling = [(1, 1)] * 3
        self.quality = 75
        self.mode = 'base'
        self.script = 'std'
        self.huff = None
        self.restart = 0
        self.dri_zero = False
        self.jfif = True
        self.exif = 0
        self.exif_order = 'II'
        self.exif_full = True
        self.comment = None
        for k, v in kw.items():
            if not hasattr(self, k):
                raise TypeError('unknown option ' + k)
            setattr(self, k, v)

    def huffman(self):
        return self.huff or ('opt' if self.mode == 'prog' else 'k')


def make_scans(fr, o):
    allc = tuple(range(len(fr.comps)))
    if o.mode == 'base':
        if len(allc) > 1 and not fr.interleavable(allc):
            raise ValueError('%d blocks per MCU: cannot interleave, use mode nint' %
                             sum(c.h * c.v for c in fr.comps))
        return [(allc, 0, 63, 0, 0)]
    if o.mode == 'nint':
        return [((c,), 0, 63, 0, 0) for c in allc]
    if o.mode == 'prog':
        return list(o.script) if isinstance(o.script, (list, tuple)) else prog_script(fr, o.script)
    raise ValueError('unknown mode ' + o.mode)


def encode(fr, o):
    """JPEG bytes for frame fr (coefficients already computed) with options o; also returns the scan list."""
    prog = o.mode == 'prog'
    huff = o.huffman()
    scans = make_scans(fr, o)
    check_scans(fr, scans, prog)
    if not 0 <= o.restart <= 65535:
        raise ValueError('restart interval out of range')
    out = bytearray(b'\xFF\xD8')
    if o.jfif:
        out += jfif_segment()
    if o.exif:
        out += exif_segment(o.exif, o.exif_order, o.exif_full, fr.w, fr.h)
    if o.comment:
        out += segment(0xFE, o.comment.encode('ascii'))
    tabs = [(0, fr.qts[0])] + ([(1, fr.qts[1])] if len(fr.comps) > 1 else [])
    if o.mode == 'nint':                        # one DQT segment per table here, one for both elsewhere
        for t in tabs:
            out += dqt_segment([t])
    else:
        out += dqt_segment(tabs)
    out += sof_segment(fr, prog)
    if o.restart or o.dri_zero:
        out += segment(0xDD, struct.pack('>H', o.restart))
    std_codes = {k: canonical_codes(*v) for k, v in STD_TABLES.items()}
    defined = set()
    for idx, sc in enumerate(scans):
        tok = encode_scan(fr, sc, o.restart, prog, 1 if (prog and huff == 'k') else 0x7FFF)
        used = sorted({t[0] for t in tok if t[0] >= 0})
        if huff == 'opt':
            freq = {k: {} for k in used}
            for t in tok:
                if t[0] >= 0:
                    d = freq[t[0]]
                    d[t[1]] = d.get(t[1], 0) + 1
            tables = [(k, optimal_table(freq[k])) for k in used]
            if tables:
                out += dht_segment(tables)
            codes = {k: canonical_codes(*tb) for k, tb in tables}
        else:
            if o.mode == 'nint':                # separate DHT segments, each table just before its first scan
                for k in used:
                    if k not in defined:
                        out += dht_segment([(k, STD_TABLES[k])])
                        defined.add(k)
            elif idx == 0:                      # all tables in one segment
                keys = [0, 4] + ([1, 5] if len(fr.comps) > 1 else [])
                out += dht_segment([(k, STD_TABLES[k]) for k in keys])
            codes = std_codes
        out += sos_segment(fr, sc, prog)
        out += emit_tokens(tok, codes)
    out += b'\xFF\xD9'
    return bytes(out), scans


# ------------------------------------------------------------------------------------------------ checking decoder

class JpegError(Exception):
    pass


class BitReader:
    __slots__ = ('d', 'p', 'acc', 'n')

    def __init__(self, d):
        self.d, self.p, self.acc, self.n = d, 0, 0, 0

    def bit(self):
        if not self.n:
            if self.p >= len(self.d):
                raise JpegError('entropy-coded data ran out')
            self.acc = self.d[self.p]
            self.p += 1
            self.n = 8
        self.n -= 1
        return (self.acc >> self.n) & 1

    def get(self, k):
        v = 0
        for _ in range(k):
            v = (v << 1) | self.bit()
        return v

    def huff(self, look):
        code = 0
        for ln in range(1, 17):
            code = (code << 1) | self.bit()
            s = look.get((ln << 16) | code)
            if s is not None:
                return s
        raise JpegError('no such Huffman code')

    def end(self):
        if self.n and (self.acc & ((1 << self.n) - 1)) != (1 << self.n) - 1:
            raise JpegError('padding bits are not all ones')
        if self.p != len(self.d):
            raise JpegError('%d bytes left over in an interval' % (len(self.d) - self.p))


def _extend(v, s):
    return v - (1 << s) + 1 if s and v < (1 << (s - 1)) else v


def decode_coefficients(data):
    """Parse a SOF0/SOF2 Huffman JPEG and entropy-decode it to quantized coefficients, strictly: any deviation
    from T.81 that this encoder could make (bad codes, wrong RST order, leftover bits, EOBRUN across an interval,
    coefficients not fully refined) raises JpegError. Returns (frame, info)."""
    if data[:2] != b'\xFF\xD8':
        raise JpegError('no SOI')
    pos = 2
    looks = {}
    qts = {}
    ri = 0
    fr = None
    prog = False
    state = None
    info = {'scans': 0, 'orientation': None, 'jfif': False, 'markers': []}
    while True:
        if pos + 1 >= len(data) or data[pos] != 0xFF:
            raise JpegError('marker expected at %d' % pos)
        m = data[pos + 1]
        pos += 2
        info['markers'].append(m)
        if m == 0xD9:
            if pos != len(data):
                raise JpegError('data after EOI')
            break
        if 0xD0 <= m <= 0xD7 or m in (0x01, 0xD8, 0xFF):
            raise JpegError('unexpected marker %02X' % m)
        ln = (data[pos] << 8) | data[pos + 1]
        seg = data[pos + 2:pos + ln]
        if len(seg) != ln - 2:
            raise JpegError('segment cut short')
        pos += ln
        if m in (0xC0, 0xC2):
            if fr is not None:
                raise JpegError('two frames')
            if seg[0] != 8:
                raise JpegError('precision %d' % seg[0])
            h, w = struct.unpack_from('>HH', seg, 1)
            nf = seg[5]
            if len(seg) != 6 + 3 * nf:
                raise JpegError('SOF length')
            samp = [(seg[6 + 3 * i + 1] >> 4, seg[6 + 3 * i + 1] & 15) for i in range(nf)]
            fr = Frame(w, h, samp)
            for i, c in enumerate(fr.comps):
                c.cid = seg[6 + 3 * i]
                c.tq = seg[6 + 3 * i + 2]
                c.blocks = [[0] * 64 for _ in range(c.gw * c.gh)]
            prog = m == 0xC2
            state = [[None] * 64 for _ in fr.comps]
        elif m == 0xC4:
            p = 0
            while p < len(seg):
                tc, th = seg[p] >> 4, seg[p] & 15
                if tc > 1 or th > 3:
                    raise JpegError('DHT class/id')
                bits = list(seg[p + 1:p + 17])
                vals = list(seg[p + 17:p + 17 + sum(bits)])
                p += 17 + sum(bits)
                codes = canonical_codes(bits, vals)
                looks[tc * 4 + th] = {(ln << 16) | code: s for s, (code, ln) in codes.items()}
            if p != len(seg):
                raise JpegError('DHT length')
        elif m == 0xDB:
            p = 0
            while p < len(seg):
                if seg[p] >> 4:
                    raise JpegError('16-bit DQT')
                qts[seg[p] & 15] = list(seg[p + 1:p + 65])
                p += 65
            if p != len(seg):
                raise JpegError('DQT length')
        elif m == 0xDD:
            ri = (seg[0] << 8) | seg[1]
        elif m == 0xDA:
            if fr is None:
                raise JpegError('SOS before SOF')
            pos = _decode_scan(data, pos, seg, fr, prog, looks, ri, state)
            info['scans'] += 1
        elif m == 0xE0 and seg[:5] == b'JFIF\x00':
            info['jfif'] = True
        elif m == 0xE1 and seg[:6] == b'Exif\x00\x00':
            info['orientation'] = _exif_orientation(bytes(seg[6:]))
        elif m in (0xC1, 0xC3) or 0xC5 <= m <= 0xCF:
            raise JpegError('unsupported SOF%X' % (m - 0xC0))
    if fr is None:
        raise JpegError('no frame')
    for ci, st in enumerate(state):
        if any(a != 0 for a in st):
            raise JpegError('component %d not fully coded' % ci)
    for c in fr.comps:
        if c.tq not in qts:
            raise JpegError('quantization table %d missing' % c.tq)
    info['qts'] = qts
    return fr, info


def _exif_orientation(t):
    if t[:4] == b'II*\x00':
        e = '<'
    elif t[:4] == b'MM\x00*':
        e = '>'
    else:
        raise JpegError('bad TIFF header')
    off = struct.unpack_from(e + 'I', t, 4)[0]
    n = struct.unpack_from(e + 'H', t, off)[0]
    found = None
    last = -1
    for i in range(n):
        tag, typ, cnt = struct.unpack_from(e + 'HHI', t, off + 2 + 12 * i)
        if tag <= last:
            raise JpegError('IFD0 tags not ascending')
        last = tag
        if tag == 0x0112:
            if typ != 3 or cnt != 1:
                raise JpegError('Orientation not one SHORT')
            found = struct.unpack_from(e + 'H', t, off + 2 + 12 * i + 8)[0]
    return found


def _decode_scan(data, pos, seg, fr, prog, looks, ri, state):
    ns = seg[0]
    if len(seg) != 4 + 2 * ns or not 1 <= ns <= 4:
        raise JpegError('SOS length')
    byid = {c.cid: i for i, c in enumerate(fr.comps)}
    comps, sel = [], {}
    for i in range(ns):
        cid, t = seg[1 + 2 * i], seg[2 + 2 * i]
        if cid not in byid:
            raise JpegError('SOS names component %d' % cid)
        comps.append(byid[cid])
        sel[byid[cid]] = (t >> 4, t & 15)
    ss, se, ah, al = seg[1 + 2 * ns], seg[2 + 2 * ns], seg[3 + 2 * ns] >> 4, seg[3 + 2 * ns] & 15
    try:
        check_scans_one(fr, comps, ss, se, ah, al, prog, state)
    except ValueError as ex:
        raise JpegError(str(ex))
    # split the entropy-coded data at RSTn markers, removing stuffed zero bytes
    intervals, rsts, cur = [], [], bytearray()
    i = pos
    while True:
        if i >= len(data):
            raise JpegError('scan runs into the end of the file')
        b = data[i]
        if b != 0xFF:
            cur.append(b)
            i += 1
            continue
        nxt = data[i + 1]
        if nxt == 0:
            cur.append(0xFF)
            i += 2
        elif 0xD0 <= nxt <= 0xD7:
            intervals.append(cur)
            rsts.append(nxt - 0xD0)
            cur = bytearray()
            i += 2
        else:
            intervals.append(cur)
            break
    mcus = fr.mcus(comps)
    nint = cdiv(len(mcus), ri) if ri else 1
    if len(intervals) != nint:
        raise JpegError('%d restart intervals, expected %d' % (len(intervals), nint))
    if rsts != [k & 7 for k in range(nint - 1)]:
        raise JpegError('RST markers out of order')
    if not prog:
        kind = 'seq'
    elif ss == 0:
        kind = 'dcf' if ah == 0 else 'dcr'
    else:
        kind = 'acf' if ah == 0 else 'acr'
    for ci in comps:
        td, ta = sel[ci]
        if kind in ('seq', 'dcf') and td not in looks:
            raise JpegError('DC table %d undefined' % td)
        if kind in ('seq', 'acf', 'acr') and 4 + ta not in looks:
            raise JpegError('AC table %d undefined' % ta)
    band = ZZ[ss:se + 1]
    p1 = 1 << al
    per = ri if ri else len(mcus)
    for iv, chunk in enumerate(intervals):
        rd = BitReader(chunk)
        pred = [0] * len(fr.comps)
        eobrun = 0
        for mcu in mcus[iv * per:(iv + 1) * per]:
            for ci, bi in mcu:
                blk = fr.comps[ci].blocks[bi]
                td, ta = sel[ci]
                if kind in ('seq', 'dcf'):
                    s = rd.huff(looks[td])
                    if s > 11:
                        raise JpegError('DC category %d' % s)
                    pred[ci] += _extend(rd.get(s), s)
                    blk[0] = pred[ci] << al
                    if kind == 'dcf':
                        continue
                    look = looks[4 + ta]
                    k = 1
                    while k < 64:
                        rs = rd.huff(look)
                        r, s = rs >> 4, rs & 15
                        if s == 0:
                            if r == 15:
                                k += 16
                                continue
                            if r:
                                raise JpegError('EOBn in a sequential scan')
                            break
                        k += r
                        if k > 63:
                            raise JpegError('run past coefficient 63')
                        blk[ZZ[k]] = _extend(rd.get(s), s)
                        k += 1
                    if k > 64:
                        raise JpegError('ZRL past coefficient 63')
                elif kind == 'dcr':
                    blk[0] |= rd.bit() << al
                elif kind == 'acf':
                    if eobrun:
                        eobrun -= 1
                        continue
                    look = looks[4 + ta]
                    k = ss
                    while k <= se:
                        rs = rd.huff(look)
                        r, s = rs >> 4, rs & 15
                        if s == 0:
                            if r == 15:
                                k += 16
                                if k > se + 1:
                                    raise JpegError('ZRL past the band')
                                continue
                            eobrun = (1 << r) + rd.get(r) - 1
                            break
                        k += r
                        if k > se:
                            raise JpegError('run past the band')
                        blk[band[k - ss]] = _extend(rd.get(s), s) * p1
                        k += 1
                else:  # acr
                    look = looks[4 + ta]
                    k = ss
                    if not eobrun:
                        while k <= se:
                            rs = rd.huff(look)
                            r, s = rs >> 4, rs & 15
                            val = 0
                            if s:
                                if s != 1:
                                    raise JpegError('refinement symbol with size %d' % s)
                                val = p1 if rd.bit() else -p1
                            elif r != 15:
                                eobrun = (1 << r) + rd.get(r)
                                break
                            placed = False
                            while k <= se:
                                z = band[k - ss]
                                cv = blk[z]
                                k += 1
                                if cv:
                                    if rd.bit():
                                        if cv & p1:
                                            raise JpegError('correction bit already set')
                                        blk[z] = cv + p1 if cv > 0 else cv - p1
                                elif r == 0:
                                    if val:
                                        blk[z] = val
                                    placed = True
                                    break
                                else:
                                    r -= 1
                            if not placed:
                                raise JpegError('refinement run past the band')
                    if eobrun:
                        while k <= se:
                            z = band[k - ss]
                            cv = blk[z]
                            if cv and rd.bit():
                                if cv & p1:
                                    raise JpegError('correction bit already set')
                                blk[z] = cv + p1 if cv > 0 else cv - p1
                            k += 1
                        eobrun -= 1
        if eobrun:
            raise JpegError('EOBRUN %d runs past the end of an interval' % eobrun)
        rd.end()
    return i


def check_scans_one(fr, comps, ss, se, ah, al, prog, state):
    """check_scans for one scan as it arrives, updating state."""
    if len(comps) > 1 and not fr.interleavable(comps):
        raise ValueError('more than 10 blocks per MCU')
    if not prog and (ss, se, ah, al) != (0, 63, 0, 0):
        raise ValueError('sequential scan with Ss %d Se %d Ah %d Al %d' % (ss, se, ah, al))
    if prog:
        if ss == 0 and se != 0 or ss > se or se > 63 or (ss > 0 and len(comps) != 1):
            raise ValueError('bad progressive band %d..%d' % (ss, se))
        if al > 13 or (ah and al != ah - 1):
            raise ValueError('bad Ah %d Al %d' % (ah, al))
    for ci in comps:
        st = state[ci]
        if ss > 0 and st[0] is None:
            raise ValueError('AC before DC')
        for k in range(ss, se + 1):
            if (ah == 0 and st[k] is not None) or (ah and st[k] != ah):
                raise ValueError('coefficient %d: Ah %d after Al %r' % (k, ah, st[k]))
            st[k] = al


def verify_file(jpg, coef=None):
    """Decode jpg, compare with its sidecar. Returns (ok, message, info)."""
    with open(jpg, 'rb') as fh:
        data = fh.read()
    coef = coef or os.path.splitext(jpg)[0] + '.coef'
    try:
        fr, info = decode_coefficients(data)
    except (JpegError, ValueError, IndexError, struct.error) as ex:
        return False, 'decode failed: %s' % ex, None
    with open(coef, 'rb') as fh:
        want = fh.read()
    got = sidecar_bytes(fr)
    if got != want:
        return False, 'coefficients differ from %s' % os.path.basename(coef), info
    return True, 'ok', info


# ------------------------------------------------------------------------------------------------ suite

SAMPLINGS = {
    'g': [(1, 1)],
    'g22': [(2, 2)],                            # one component with factors 2x2 (non-interleaved, MCU = 1 block)
    '444': [(1, 1), (1, 1), (1, 1)],
    '422': [(2, 1), (1, 1), (1, 1)],
    '420': [(2, 2), (1, 1), (1, 1)],
    '440': [(1, 2), (1, 1), (1, 1)],
    '411': [(4, 1), (1, 1), (1, 1)],
    '410': [(4, 2), (1, 1), (1, 1)],            # 10 blocks per MCU, the most allowed
    'odd': [(2, 2), (1, 2), (2, 1)],
    'y31': [(3, 1), (1, 1), (1, 1)],            # ratio 3
    'cbig': [(1, 1), (2, 2), (1, 1)],           # Cb has the largest factors, Y is subsampled
    'frac': [(3, 2), (2, 1), (1, 1)],           # ratios 3/2 and 3
    'y44': [(4, 4), (1, 1), (1, 1)],            # 18 blocks per MCU: only non-interleaved scans
}

MODES = {
    'base': dict(mode='base', huff='k'),        # SOF0, one interleaved scan, Annex K tables
    'bopt': dict(mode='base', huff='opt'),      # SOF0, one interleaved scan, optimal tables
    'nint': dict(mode='nint', huff='k'),        # SOF0, one scan per component, Annex K tables
    'nopt': dict(mode='nint', huff='opt'),      # SOF0, one scan per component, optimal tables per scan
    'pstd': dict(mode='prog', script='std'),    # SOF2 scripts, optimal tables per scan
    'pspec': dict(mode='prog', script='spec'),
    'pdeep': dict(mode='prog', script='deep'),
    'pbit': dict(mode='prog', script='bit'),
    'pk': dict(mode='prog', script='std', huff='k'),   # SOF2 with Annex K tables, so no EOB runs
}


def parse_sampling(text):
    if text in SAMPLINGS:
        return SAMPLINGS[text]
    out = []
    for part in text.split(','):
        a, b = part.lower().split('x')
        out.append((int(a), int(b)))
    if len(out) not in (1, 3):
        raise ValueError('need 1 or 3 components')
    return out


def case_record(name, img, srcname, samp_name, fr, o, scans, size):
    pattern, seed, w, h = img
    prog = o.mode == 'prog'
    return {
        'file': name + '.jpg', 'coef': name + '.coef', 'src': 'src/' + srcname,
        'pattern': pattern, 'seed': seed, 'width': w, 'height': h,
        'components': len(fr.comps), 'sampling': samp_name, 'factors': [list(s) for s in fr.sampling],
        'quality': o.quality, 'sof': 2 if prog else 0,
        'mode': {'base': 'baseline-interleaved', 'nint': 'baseline-noninterleaved', 'prog': 'progressive'}[o.mode],
        'script': (o.script if isinstance(o.script, str) else 'custom') if prog else None,
        'huffman': {'k': 'annexk', 'opt': 'optimal'}[o.huffman()],
        'restart': o.restart, 'dri_zero': o.dri_zero, 'jfif': o.jfif,
        'exif': {'orientation': o.exif, 'byte_order': o.exif_order, 'full': o.exif_full} if o.exif else None,
        'orientation': o.exif or None, 'comment': o.comment,
        'scans': [[list(c), ss, se, ah, al] for c, ss, se, ah, al in scans], 'bytes': size,
        'blocks': [[c.bw, c.bh] for c in fr.comps],
    }


def build_suite(outdir, seed=1, log=print):
    os.makedirs(os.path.join(outdir, 'src'), exist_ok=True)
    images, frames, cases, names = {}, {}, [], set()

    def image(pattern, s, w, h):
        key = (pattern, s, w, h)
        if key not in images:
            rgb = synth(w, h, s, pattern)
            fn = '%s_s%d_%dx%d.raw' % (pattern, s, w, h)
            write_raw(os.path.join(outdir, 'src', fn), w, h, rgb)
            images[key] = (rgb, fn)
        return key

    def add(part, samp, mode, img, q=75, restart=0, tag='', **kw):
        pattern, s, w, h = img
        name = '%s_%s_%s%s_%dx%d%s%s%s' % (part, samp, mode, '' if q == 75 else '_q%d' % q, w, h,
                                          '_r%d' % restart if restart else '',
                                          '' if pattern == 'mix' else '_' + pattern, tag)
        if name in names:
            raise ValueError('duplicate case ' + name)
        names.add(name)
        rgb, srcname = images[img]
        fkey = (img, samp, q)
        if fkey not in frames:
            frames[fkey] = build_frame(rgb, w, h, SAMPLINGS[samp], q)
        fr = frames[fkey]
        o = Opts(sampling=SAMPLINGS[samp], quality=q, restart=restart, **dict(MODES[mode], **kw))
        data, scans = encode(fr, o)
        with open(os.path.join(outdir, name + '.jpg'), 'wb') as fh:
            fh.write(data)
        with open(os.path.join(outdir, name + '.coef'), 'wb') as fh:
            fh.write(sidecar_bytes(fr))
        rec = case_record(name, img, srcname, samp, fr, o, scans, len(data))
        rec['group'] = '%s-q%d-%dx%d-%s%d' % (samp, q, w, h, pattern, s)
        cases.append(rec)

    # mat: every sampling with every mode, two sizes that are not multiples of any MCU
    for w, h, s in ((61, 45, seed), (17, 13, seed + 1)):
        img = image('mix', s, w, h)
        for samp, factors in SAMPLINGS.items():
            fr = Frame(w, h, factors)
            for mode in MODES:
                if MODES[mode]['mode'] == 'base' and len(factors) > 1 and not fr.interleavable(range(3)):
                    continue
                add('mat', samp, mode, img)
    log('mat done (%d)' % len(cases))
    # rst: restart intervals
    img = image('mix', seed, 61, 45)
    for samp in ('420', '444', 'g', 'odd'):
        for mode in ('base', 'nint', 'pstd', 'pspec', 'pdeep'):
            for ri in (1, 3, 7):
                add('rst', samp, mode, img, restart=ri)
    add('rst', '420', 'base', img, tag='_dri0', dri_zero=True)
    big = image('mix', seed + 3, 333, 221)
    add('rst', '420', 'base', big, restart=5)
    add('rst', '420', 'pstd', big, restart=5)
    add('rst', '420', 'pdeep', big, restart=64)
    add('rst', '422', 'pbit', big, restart=13)
    add('rst', '422', 'base', big, restart=13)
    log('rst done (%d)' % len(cases))
    # qty: quality sweep
    sm = image('smooth', seed + 4, 61, 45)
    for q in (1, 10, 20, 30, 40, 50, 60, 70, 80, 90, 95, 100):
        for mode in ('base', 'pstd', 'pbit'):
            add('qty', '420', mode, img, q=q)
        add('qty', '444', 'base', sm, q=q)
        add('qty', '420', 'base', sm, q=q)
        add('qty', '420', 'pdeep', sm, q=q)
    for samp, factors in SAMPLINGS.items():
        if samp in ('444', '420'):
            continue
        fr = Frame(61, 45, factors)
        mode = 'base' if len(factors) == 1 or fr.interleavable(range(3)) else 'nint'
        add('qty', samp, mode, sm, q=90)
        add('qty', samp, 'pstd', sm, q=90)
    log('qty done (%d)' % len(cases))
    # size: odd sizes
    for w, h in ((1, 1), (2, 2), (7, 9), (8, 8), (9, 9), (15, 17), (16, 16), (17, 13), (31, 33), (33, 31),
                 (1, 37), (37, 1), (100, 75), (333, 221)):
        im = image('mix', seed + 2, w, h)
        add('size', '420', 'base', im)
        add('size', '420', 'pstd', im)
        add('size', '422', 'pdeep', im)
        add('size', '422', 'base', im)
        add('size', 'g', 'pspec', im)
        add('size', 'g', 'base', im)
        add('size', 'odd', 'pbit', im)
        add('size', 'odd', 'base', im)
    log('size done (%d)' % len(cases))
    # exif: orientation 1..8 in both byte orders; II files also have JFIF, MM files not; even ones carry more tags
    for order in ('II', 'MM'):
        for orient in range(1, 9):
            add('exif', '420', 'base', img, tag='_o%d%s' % (orient, order.lower()), exif=orient, exif_order=order,
                exif_full=orient % 2 == 0, jfif=order == 'II',
                comment='orientation %d' % orient if orient in (3, 6) else None)
    for orient in (6, 8):
        add('exif', '420', 'pstd', img, tag='_o%dmm' % orient, exif=orient, exif_order='MM', exif_full=True,
            jfif=False)
        add('exif', 'g', 'base', img, tag='_o%dii' % orient, exif=orient, exif_order='II', exif_full=False)
    add('exif', '444', 'base', img, tag='_nojfif', jfif=False)
    add('exif', '444', 'pstd', img, tag='_nojfif', jfif=False)
    log('exif done (%d)' % len(cases))
    # big: EOB runs reaching 32767 (2048x1032 grey, constant 8x8 blocks: 33024 blocks per band)
    flat = image('flat', seed, 2048, 1032)
    add('big', 'g', 'base', flat)
    add('big', 'g', 'pstd', flat)
    add('big', 'g', 'pk', flat)
    # EOB runs of 1100, 2100, 4200, 8300 and 3112 blocks (EOB10..EOB13); quality 100 so the noise blocks are
    # nonzero in every band at every Al
    runs = image('runs', seed, 1536, 784)
    add('big', 'g', 'base', runs, q=100)
    add('big', 'g', 'pstd', runs, q=100)
    add('big', 'g', 'pbit', runs, q=100)
    # chained symbol counts: the optimal AC table is length-limited by K.3; a one-symbol DC table
    hf = image('huff', seed, 664, 664)
    add('big', 'g', 'bopt', hf, q=50)
    add('big', 'g', 'base', hf, q=50)
    add('big', 'g', 'pspec', hf, q=50)
    log('big done (%d)' % len(cases))
    for c in cases:
        hm = max(f[0] for f in c['factors'])
        vm = max(f[1] for f in c['factors'])
        if any(hm % f[0] or vm % f[1] for f in c['factors']):
            c['note'] = 'non-integer sampling ratio (valid T.81); the Windows JPEG decoders refuse it'

    groups = {}
    for c in cases:
        groups.setdefault(c['group'], []).append(c['file'])
    doc = {
        'generator': 'tests/jpeg_enc.py suite', 'seed': seed,
        'coef_format': 'JCOF, u16 ncomp, per component u16 bw, u16 bh, bw*bh blocks of 64 int16, natural order, '
                       'quantized, little-endian; component blocks only, no MCU padding blocks',
        'groups': groups,
        'cases': cases,
    }
    with open(os.path.join(outdir, 'cases.json'), 'w') as fh:
        json.dump(doc, fh, indent=1)
    return cases


# ------------------------------------------------------------------------------------------------ CLI

def cmd_encode(a):
    w, h, rgb = read_raw(a.input)
    samp = parse_sampling(a.sampling) if a.sampling else ([(1, 1)] if a.grey else SAMPLINGS['420'])
    if a.grey and len(samp) != 1:
        raise SystemExit('--grey needs a single sampling factor (e.g. --sampling 1x1)')
    o = Opts(sampling=samp, quality=a.quality, mode=a.mode, script=a.script, huff=a.huff, restart=a.restart,
             dri_zero=a.dri_zero, jfif=not a.no_jfif, exif=a.exif, exif_order=a.exif_order,
             exif_full=not a.exif_min, comment=a.comment)
    if a.exif and not 1 <= a.exif <= 8:
        raise SystemExit('--exif takes an orientation 1..8')
    fr = build_frame(rgb, w, h, samp, a.quality)
    data, scans = encode(fr, o)
    with open(a.output, 'wb') as fh:
        fh.write(data)
    coef = os.path.splitext(a.output)[0] + '.coef'
    with open(coef, 'wb') as fh:
        fh.write(sidecar_bytes(fr))
    print('%s: %d bytes, %d scan%s; %s' % (a.output, len(data), len(scans), '' if len(scans) == 1 else 's', coef))


def cmd_gen(a):
    write_raw(a.output, a.width, a.height, synth(a.width, a.height, a.seed, a.pattern))


def cmd_suite(a):
    cases = build_suite(a.outdir, a.seed)
    print('%d JPEGs (+ %d .coef) in %s, listed in cases.json' % (len(cases), len(cases), a.outdir))


def cmd_verify(a):
    bad = total = 0
    for path in a.paths:
        if os.path.isdir(path):
            cj = os.path.join(path, 'cases.json')
            with open(cj) as fh:
                doc = json.load(fh)
            coefs = {}
            for c in doc['cases']:
                total += 1
                ok, msg, info = verify_file(os.path.join(path, c['file']), os.path.join(path, c['coef']))
                if ok and info['orientation'] != c['orientation']:
                    ok, msg = False, 'Exif orientation %r, expected %r' % (info['orientation'], c['orientation'])
                if ok and info['scans'] != len(c['scans']):
                    ok, msg = False, '%d scans, expected %d' % (info['scans'], len(c['scans']))
                if ok and info['jfif'] != c['jfif']:
                    ok, msg = False, 'JFIF presence wrong'
                if not ok:
                    bad += 1
                    print('FAIL %s: %s' % (c['file'], msg))
                with open(os.path.join(path, c['coef']), 'rb') as fh:
                    coefs[c['file']] = fh.read()
            for g, files in doc['groups'].items():
                if len({coefs[f] for f in files}) != 1:
                    bad += 1
                    print('FAIL group %s: sidecars differ' % g)
        else:
            total += 1
            ok, msg, info = verify_file(path)
            if not ok:
                bad += 1
            print('%s %s: %s' % ('ok  ' if ok else 'FAIL', path, msg))
    print('%d checked, %d failed' % (total, bad))
    return 1 if bad else 0


def main(argv=None):
    ap = argparse.ArgumentParser(description='JPEG test encoder (baseline and progressive) for GVG.')
    sub = ap.add_subparsers(dest='cmd', required=True)
    p = sub.add_parser('suite', help='write the test suite')
    p.add_argument('outdir')
    p.add_argument('--seed', type=int, default=1)
    p.set_defaults(fn=cmd_suite)
    p = sub.add_parser('encode', help='encode one raw RGB image')
    p.add_argument('input')
    p.add_argument('output')
    p.add_argument('--sampling', help='preset (%s) or HxV[,HxV,HxV] per component; default 420'
                   % ' '.join(SAMPLINGS))
    p.add_argument('--grey', action='store_true', help='one component (luma of the RGB input)')
    p.add_argument('--quality', type=int, default=75, help='1..100, scales the Annex K tables (default 75)')
    p.add_argument('--mode', choices=('base', 'nint', 'prog'), default='base',
                   help='base: SOF0 interleaved; nint: SOF0 one scan per component; prog: SOF2')
    p.add_argument('--script', choices=SCRIPTS, default='std', help='progressive scan script (default std)')
    p.add_argument('--huff', choices=('k', 'opt'), help='Annex K tables or optimal ones (default k for SOF0, '
                   'opt for SOF2; k in SOF2 limits EOB runs to 1)')
    p.add_argument('--restart', type=int, default=0, help='restart interval in MCUs (DRI), 0 = none')
    p.add_argument('--dri-zero', action='store_true', help='write a DRI segment with interval 0')
    p.add_argument('--no-jfif', action='store_true', help='leave out the APP0 JFIF segment')
    p.add_argument('--exif', type=int, default=0, help='write APP1 Exif with this Orientation (1..8)')
    p.add_argument('--exif-order', choices=('II', 'MM'), default='II', help='Exif byte order')
    p.add_argument('--exif-min', action='store_true', help='Exif IFD0 with Orientation only')
    p.add_argument('--comment', help='COM segment text')
    p.set_defaults(fn=cmd_encode)
    p = sub.add_parser('gen', help='write a synthetic raw image')
    p.add_argument('width', type=int)
    p.add_argument('height', type=int)
    p.add_argument('output')
    p.add_argument('--seed', type=int, default=1)
    p.add_argument('--pattern', choices=PATTERNS, default='mix')
    p.set_defaults(fn=cmd_gen)
    p = sub.add_parser('verify', help='decode JPEGs and compare with their .coef sidecars')
    p.add_argument('paths', nargs='+')
    p.set_defaults(fn=cmd_verify)
    a = ap.parse_args(argv)
    return a.fn(a) or 0


if __name__ == '__main__':
    sys.exit(main())
