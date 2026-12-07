# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Apple ProRes frames written from SMPTE RDD 36:2022, for tests/prores_check.py, and QuickTime, Matroska and AVI
files of them.

The frames aren't pictures of anything: each block's quantized coefficients are made up (smooth DC, sparse AC with
now and then a large level, a full block or an empty one), so that a decoder's coefficients, quantization indices
and alpha can be checked exactly and its samples against RDD 36's formulas (reference(), in doubles). Every choice
the syntax leaves to an encoder is varied: header sizes past their contents, the slice size (log2 0 to 3), stuffing,
zero bytes after a component's data, alpha differences escaped or not, custom matrices for luma, chroma or both,
quantization indices 1 to 224, and (as FFmpeg's encoder writes) components of no bytes at all when all theirs are 0.

    import prores_enc
    f = prores_enc.encode(prores_enc.Config(width=100, height=58, chroma=2, interlace=1), seed=1)
    f.data, f.qf, f.qindex, f.alpha, f.weights

Needs numpy."""
import random
import struct
from dataclasses import dataclass, field

import numpy as np

# Figures 4 and 5: each raster position's (v * 8 + u) place in the scan, progressive frames and fields
SCAN_FRAME = [0, 1, 4, 5, 16, 17, 21, 22, 2, 3, 6, 7, 18, 20, 23, 28, 8, 9, 12, 13, 19, 24, 27, 29, 10, 11, 14, 15,
              25, 26, 30, 31, 32, 33, 37, 38, 45, 46, 53, 54, 34, 36, 39, 44, 47, 52, 55, 60, 35, 40, 43, 48, 51, 56,
              59, 61, 41, 42, 49, 50, 57, 58, 62, 63]
SCAN_FIELD = [0, 2, 8, 10, 32, 34, 35, 41, 1, 3, 9, 11, 33, 36, 40, 42, 4, 6, 12, 14, 37, 39, 43, 49, 5, 7, 13, 15,
              38, 44, 48, 50, 16, 18, 19, 25, 45, 47, 51, 57, 17, 20, 24, 26, 46, 52, 56, 58, 21, 23, 27, 30, 53, 55,
              59, 62, 22, 28, 29, 31, 54, 60, 61, 63]

# Golomb combination codes as (lastRiceQ, kRice, kExp); EXP_GOLOMB_CODE(k) is (0, k, k + 1) (7.1.1.1)
FIRST_DC = (0, 5, 6)                                         # 7.1.1.3
DC_CODES = [(0, 0, 1), (0, 1, 2), (1, 2, 3), (0, 3, 4)]      # table 9, by |previousDCDiff| (3 and above: the last)
RUN_CODES = [(2, 0, 1), (2, 0, 1), (1, 0, 1), (1, 0, 1), (0, 0, 1), (1, 1, 2), (1, 1, 2), (1, 1, 2), (1, 1, 2),
             (0, 1, 2), (0, 1, 2), (0, 1, 2), (0, 1, 2), (0, 1, 2), (0, 1, 2), (0, 2, 3)]  # table 10, by previousRun
LEVEL_CODES = [(2, 0, 2), (1, 0, 1), (2, 0, 1), (0, 0, 1), (0, 1, 2), (0, 1, 2), (0, 1, 2), (0, 1, 2),
               (0, 2, 3)]  # table 11, by previousLevelSymbol

# Where each block of a macroblock lies (x, y): luma's, 4:2:2 chroma's, 4:4:4 chroma's (7.2.2)
LUMA_AT = [(0, 0), (8, 0), (0, 8), (8, 8)]
CHROMA422_AT = [(0, 0), (0, 8)]
CHROMA444_AT = [(0, 0), (0, 8), (8, 0), (8, 8)]

FOURCC = {2: b'apcn', 3: b'ap4h'}


class Bits:
    """A bit string, most significant bit first"""

    def __init__(self):
        self.parts = []
        self.n = 0

    def put(self, value, n):
        if n:
            self.parts.append(format(value & ((1 << n) - 1), '0%db' % n))
            self.n += n

    def code(self, sym, c):
        """sym (>= 0) in the combination code c = (lastRiceQ, kRice, kExp)"""
        last, rice, exp = c
        if sym < (last + 1) << rice:  # Golomb-Rice: q zeros, a one, rice bits
            self.put(1, (sym >> rice) + 1)
            self.put(sym, rice)
        else:  # lastRiceQ + 1 zeros, then the exponential-Golomb code of order kExp of the rest
            m = sym - ((last + 1) << rice) + (1 << exp)
            q = m.bit_length() - exp - 1
            self.put(0, last + 1 + q)
            self.put(m, m.bit_length())

    def align(self):
        self.put(0, -self.n % 8)

    def bytes(self):
        assert self.n % 8 == 0
        s = ''.join(self.parts)
        return int(s, 2).to_bytes(self.n // 8, 'big') if s else b''


def signed(n):
    """S(n), 7.1.1.2"""
    return 2 * n if n >= 0 else -2 * n - 1


def put_coefficients(qfs, nblocks, rng, pad):
    """A component's scanned coefficient array (5.3.2): qfs[n * nblocks + k], scan position n of block k"""
    b = Bits()
    b.code(signed(int(qfs[0])), FIRST_DC)
    prev_dc, prev_diff = int(qfs[0]), 3
    for k in range(1, nblocks):
        d = int(qfs[k]) - prev_dc
        b.code(signed(d if prev_diff >= 0 else -d), DC_CODES[min(abs(prev_diff), 3)])
        prev_dc, prev_diff = int(qfs[k]), d
    nz = np.flatnonzero(qfs[nblocks:]) + nblocks
    prev_run, prev_level, at = 4, 1, nblocks
    for i in nz:
        run, level = int(i - at), int(qfs[i])
        b.code(run, RUN_CODES[min(prev_run, 15)])
        b.code(abs(level) - 1, LEVEL_CODES[min(prev_level, 8)])
        b.put(level < 0, 1)
        prev_run, prev_level, at = run, abs(level) - 1, i + 1
    b.align()
    return b.bytes() + b'\0' * pad


def put_alpha(values, kind, rng, escape):
    """A slice's scanned alpha array (5.3.3, 7.1.2)"""
    b = Bits()
    bits, short, sbits = (8, 8, 3) if kind == 1 else (16, 64, 6)
    prev, i, n = -1, 0, len(values)
    while i < n:
        a, run = int(values[i]), 1
        while i + run < n and run < 2048 and values[i + run] == a:
            run += 1
        d = a - prev
        if 1 <= abs(d) <= short and rng.random() >= escape:
            b.put(0, 1)
            b.put(abs(d) - 1, sbits)
            b.put(d < 0, 1)
        else:  # escaped: the difference modulo 2^bits
            b.put(1, 1)
            b.put(d, bits)
        if run == 1:
            b.put(1, 1)
        elif run <= 16:
            b.put(run - 1, 5)
        else:
            b.put(0, 5)
            b.put(run - 1, 11)
        prev, i = a, i + run
    b.align()
    return b.bytes()


def slice_sizes(width_in_mb, log2):
    """slice_size_in_mb (6.2)"""
    sizes, size, left = [], 1 << log2, width_in_mb
    while left > 0:
        while left >= size:
            sizes.append(size)
            left -= size
        size //= 2
    return sizes


def qscale(q):
    return q if q <= 128 else 128 + 4 * (q - 128)


@dataclass
class Config:
    width: int = 64
    height: int = 32
    chroma: int = 2              # 2 4:2:2, 3 4:4:4
    interlace: int = 0           # 0 progressive, 1 top field first, 2 bottom first
    alpha: int = 0               # alpha_channel_type: 0, 1 (8 bits), 2 (16)
    version: int = -1            # bitstream_version (-1: 1 with alpha, else 0)
    log2_slice: int = 3          # log2_desired_slice_size_in_mb
    luma_matrix: bool = False    # load_luma_quantization_matrix
    chroma_matrix: bool = False  # load_chroma_quantization_matrix
    q: tuple = (1, 224)          # quantization indices drawn from
    extra_frame: int = 0         # bytes past the frame header's contents
    extra_picture: int = 0       # past each picture header's
    extra_slice: int = 0         # past each slice header's
    stuffing: int = 0            # zero bytes after the pictures
    pad: int = 0                 # up to this many zero bytes after a component's data (5.3.2 allows 3)
    empty: float = 0.0           # how often a chroma component of zeros is written as no bytes (as FFmpeg's encoder
                                 # does; not RDD 36's syntax, which FFmpeg's decoder takes for chroma, not luma)
    escape: float = 0.1          # how often an alpha difference that has a short code is escaped anyway
    big: float = 0.02            # how often a level is large
    full: float = 0.02           # how often a block has every coefficient
    wild: float = 0.01           # how often a DC is anything from -5000 to 5000 (far past the range of samples)
    limit: int = 0               # if set, |QF * W * qScale| at most this (16384: the transform's input range in
                                 # Annex A, F within +-2048; FFmpeg keeps them in 16 bits)
    aspect: int = 0
    rate: int = 0
    colour: tuple = (1, 1, 1)    # color_primaries, transfer_characteristic, matrix_coefficients
    stripped: bool = False       # without frame_size and 'icpf' (Matroska's V_PRORES)


@dataclass
class Frame:
    data: bytes
    cfg: Config
    weights: tuple               # luma, chroma: 64 weights each in raster order
    mb_width: int
    mb_rows: list                # each picture's
    vsize: list                  # each picture's picture_vertical_size
    qf: np.ndarray               # [macroblock][block][64] raster QF, pictures one after another, blocks Y, Cb, Cr
    qindex: np.ndarray           # each slice's, pictures one after another
    alpha: list = field(default_factory=list)  # each picture's alpha values [lines][16 * mb_width], or None
    log2: list = field(default_factory=list)   # each picture's log2_desired_slice_size_in_mb (default: cfg's)


def make_blocks(cfg, rng, nmb, nb, q, w):
    """Made-up QF for nmb macroblocks of nb blocks each: [nmb][nb][64] raster"""
    qf = np.zeros((nmb, nb, 64), np.int64)
    qs = qscale(q)
    level = rng.uniform(-200, 200)  # the DC's sample offset, -256 to 256 being the range
    for m in range(nmb):
        for k in range(nb):
            level = min(max(level + rng.gauss(0, 30), -300), 300)
            blk = qf[m, k]
            blk[0] = int(round(level * 64 / (w[0] * qs)))
            if rng.random() < cfg.wild:
                blk[0] = rng.randint(-5000, 5000)
            r = rng.random()
            if r < cfg.full:  # every coefficient
                mx = max(1, 4096 // (w[1] * qs))
                blk[1:] = [rng.choice((-1, 1)) * rng.randint(1, mx) for _ in range(63)]
            elif r >= 0.15:  # (else the DC alone) AC: sparse, fewer further down the scan
                for z in range(1, 64):
                    if rng.random() < 0.5 * np.exp(-SCAN_POS[cfg.interlace != 0][z] / 10.0):
                        a = 1 + int(rng.expovariate(0.6))
                        if rng.random() < cfg.big:
                            a = rng.randint(50, 3000)
                        blk[z] = a if rng.random() < 0.5 else -a
            if cfg.limit:
                lim = cfg.limit // (np.array(w, np.int64) * qs)
                np.clip(blk, -lim, lim, out=blk)
    return qf


# raster position -> scan position, for drawing AC by scan place
SCAN_POS = [SCAN_FRAME, SCAN_FIELD]


def encode(cfg, seed=0):
    """One frame; returns a Frame"""
    rng = random.Random(seed)
    version = cfg.version if cfg.version >= 0 else (1 if cfg.alpha else 0)
    scan = SCAN_FIELD if cfg.interlace else SCAN_FRAME
    wl = [rng.randint(2, 63) for _ in range(64)] if cfg.luma_matrix else [4] * 64
    wc = [rng.randint(2, 63) for _ in range(64)] if cfg.chroma_matrix else list(wl)
    nb_c = 4 if cfg.chroma == 3 else 2
    mbw = (cfg.width + 15) // 16
    if cfg.interlace:
        top, bottom = (cfg.height + 1) // 2, cfg.height // 2
        vsizes = [top, bottom] if cfg.interlace == 1 else [bottom, top]
    else:
        vsizes = [cfg.height]
    sizes = slice_sizes(mbw, cfg.log2_slice)
    pics, all_qf, all_q, alphas = [], [], [], []
    for vsize in vsizes:
        rows = (vsize + 15) // 16
        table, slices = [], []
        av = None
        if cfg.alpha:
            mx = 255 if cfg.alpha == 1 else 65535
            av = np.zeros((rows * 16, mbw * 16), np.int64)
            # blocky alpha with runs of every length: a value per strip, now and then a change
            for y in range(vsize):
                x = 0
                while x < mbw * 16:
                    n = min(mbw * 16 - x, int(rng.expovariate(1 / 40.0)) + 1)
                    r = rng.random()
                    v = 0 if r < 0.3 else mx if r < 0.6 else rng.randint(0, mx)
                    if r > 0.9 and x:
                        v = int(av[y, x - 1]) + rng.choice((-1, 1)) * rng.randint(1, 70)
                        v = min(max(v, 0), mx)
                    av[y, x:x + n] = v
                    x += n
            if rng.random() < 0.5:  # whole rows alike: runs past 16, past 2048 where the slice is wide enough
                av[:vsize // 2] = av[0, 0]
        pic_qf = np.zeros((rows, mbw, 4 + 2 * nb_c, 64), np.int64)
        for i in range(rows):
            x = 0
            for s in sizes:
                q = rng.randint(*cfg.q)
                all_q.append(q)
                y = make_blocks(cfg, rng, s, 4, q, wl)
                cb = make_blocks(cfg, rng, s, nb_c, q, wc)
                cr = make_blocks(cfg, rng, s, nb_c, q, wc)
                parts = []
                for comp, nb in ((y, 4), (cb, nb_c), (cr, nb_c)):
                    # an empty component's coefficients are all zero
                    if nb == nb_c and comp is not y and rng.random() < cfg.empty:
                        comp[:] = 0
                        parts.append(b'')
                        continue
                    nblocks = s * nb
                    scanned = np.zeros(nblocks * 64, np.int64)
                    for m in range(s):
                        for b in range(nb):
                            for z in range(64):
                                scanned[scan[z] * nblocks + m * nb + b] = comp[m, b, z]
                    parts.append(put_coefficients(scanned, nblocks, rng, rng.randint(0, cfg.pad)))
                pic_qf[i, x:x + s, :4] = y
                pic_qf[i, x:x + s, 4:4 + nb_c] = cb
                pic_qf[i, x:x + s, 4 + nb_c:] = cr
                if cfg.alpha:
                    lines = 16 if i < rows - 1 else vsize - 16 * (rows - 1)
                    vals = av[16 * i:16 * i + lines, 16 * x:16 * (x + s)].reshape(-1)
                    parts.append(put_alpha(vals, cfg.alpha, rng, cfg.escape))
                hs = (8 if cfg.alpha else 6) + cfg.extra_slice
                head = bytes([hs << 3, q]) + struct.pack('>HH', len(parts[0]), len(parts[1]))
                if cfg.alpha:
                    head += struct.pack('>H', len(parts[2]))
                head += b'\0' * cfg.extra_slice
                sl = head + b''.join(parts)
                assert len(sl) < 65536, 'a slice too big for its table entry'
                table.append(len(sl))
                slices.append(sl)
                x += s
        phs = 8 + cfg.extra_picture
        body = struct.pack('>%dH' % len(table), *table) + b''.join(slices)
        n = rows * len(sizes)
        pic = bytes([phs << 3]) + struct.pack('>IH', phs + len(body), n if n <= 65535 else 0) + \
            bytes([cfg.log2_slice << 4]) + b'\0' * cfg.extra_picture + body
        pics.append(pic)
        all_qf.append(pic_qf.reshape(rows * mbw, 4 + 2 * nb_c, 64))
        alphas.append(av)
    hdr = struct.pack('>BB4sHH', 0, version, b'gvgt', cfg.width, cfg.height)
    hdr += bytes([cfg.chroma << 6 | cfg.interlace << 2, cfg.aspect << 4 | cfg.rate]) + bytes(cfg.colour)
    hdr += bytes([cfg.alpha, 0, (cfg.luma_matrix << 1) | cfg.chroma_matrix])
    if cfg.luma_matrix:
        hdr += bytes(wl)
    if cfg.chroma_matrix:
        hdr += bytes(wc)
    hdr += b'\0' * cfg.extra_frame
    hdr = struct.pack('>H', 2 + len(hdr)) + hdr
    body = hdr + b''.join(pics) + b'\0' * cfg.stuffing
    data = body if cfg.stripped else struct.pack('>I', 8 + len(body)) + b'icpf' + body
    return Frame(data, cfg, (wl, wc), mbw, [(v + 15) // 16 for v in vsizes], vsizes, np.concatenate(all_qf),
                 np.array(all_q, np.uint8), alphas, [cfg.log2_slice] * len(vsizes))


# ---------------------------------------------------------------------------
# What a decoder should make of a frame: RDD 36's 7.3 to 7.5 in doubles

_C = np.array([[(np.sqrt(0.5) if k == 0 else 1.0) / 2 * np.cos((2 * n + 1) * k * np.pi / 16) for n in range(8)]
               for k in range(8)])


def reference(f, depth, lo=None, hi=None):
    """The frame's planes at depth bits ([Y, Cb, Cr, A or None], whole macroblocks, both fields), samples clamped
    to lo..hi (default 0..2^depth - 1); for Y, Cb and Cr, where the value before rounding is within 1e-6 of a half
    (where another implementation's last bit may round it the other way); and where the sample's block has every
    value within 0..2^depth - 1 before clamping (fixed-point transforms may overflow in blocks that don't)"""
    cfg = f.cfg
    nb_c = 4 if cfg.chroma == 3 else 2
    mbw = f.mb_width
    lines = 32 * max(f.mb_rows) if cfg.interlace else 16 * f.mb_rows[0]
    cw = 16 * mbw if cfg.chroma == 3 else 8 * mbw
    lo = 0 if lo is None else lo
    hi = (1 << depth) - 1 if hi is None else hi
    planes = [np.zeros((lines, 16 * mbw), np.int64), np.zeros((lines, cw), np.int64), np.zeros((lines, cw), np.int64)]
    ties = [np.zeros(a.shape, bool) for a in planes]
    inrange = [np.zeros(a.shape, bool) for a in planes]
    first, qi = 0, 0
    alpha = np.zeros((lines, 16 * mbw), np.int64) if cfg.alpha else None
    for p, rows in enumerate(f.mb_rows):
        sizes = slice_sizes(mbw, f.log2[p] if f.log2 else cfg.log2_slice)
        slice_of = np.repeat(np.arange(len(sizes)), sizes)
        field = -1 if not cfg.interlace else (p if cfg.interlace == 1 else 1 - p)
        qf = f.qf[first:first + rows * mbw].reshape(rows, mbw, 4 + 2 * nb_c, 8, 8).astype(np.float64)
        q = f.qindex[qi:qi + rows * len(sizes)].reshape(rows, len(sizes))[:, slice_of]  # [row][mb]
        qs = np.where(q <= 128, q, 128 + 4 * (q.astype(np.int64) - 128)).astype(np.float64)
        first += rows * mbw
        qi += rows * len(sizes)
        wl = np.array(f.weights[0], np.float64).reshape(8, 8)
        wc = np.array(f.weights[1], np.float64).reshape(8, 8)
        F = qf * qs[:, :, None, None, None] / 8
        F[:, :, :4] *= wl
        F[:, :, 4:] *= wc
        px = np.einsum('vy,rmbvu,ux->rmbyx', _C, F, _C)  # f[y][x] = sum C(v)C(u)/4 F[v][u] cos cos
        x = (1 << depth) * (px + 256) / 512
        s = np.clip(np.floor(x + 0.5), lo, hi).astype(np.int64)
        tie = np.abs(x - np.floor(x) - 0.5) < 1e-6
        fits = ((x > -0.5) & (x < (1 << depth) - 0.5)).all(axis=(3, 4))  # [row][mb][block]
        fits = np.broadcast_to(fits[:, :, :, None, None], x.shape)
        pl = lambda y: y if field < 0 else 2 * y + field
        for c, (at, b0, nb, w) in enumerate(((LUMA_AT, 0, 4, 16), (CHROMA444_AT if cfg.chroma == 3 else CHROMA422_AT,
                                                                     4, nb_c, 16 if cfg.chroma == 3 else 8),
                                            (CHROMA444_AT if cfg.chroma == 3 else CHROMA422_AT, 4 + nb_c, nb_c,
                                             16 if cfg.chroma == 3 else 8))):
            pic = np.zeros((rows * 16, mbw * w), np.int64)
            pt = np.zeros((rows * 16, mbw * w), bool)
            pf = np.zeros((rows * 16, mbw * w), bool)
            for b in range(nb):
                x0, y0 = at[b]  # (block b0 + b of each macroblock: [row][mb][8][8])
                pic.reshape(rows, 16, mbw, w)[:, y0:y0 + 8, :, x0:x0 + 8] = s[:, :, b0 + b].transpose(0, 2, 1, 3)
                pt.reshape(rows, 16, mbw, w)[:, y0:y0 + 8, :, x0:x0 + 8] = tie[:, :, b0 + b].transpose(0, 2, 1, 3)
                pf.reshape(rows, 16, mbw, w)[:, y0:y0 + 8, :, x0:x0 + 8] = fits[:, :, b0 + b].transpose(0, 2, 1, 3)
            ys = [pl(y) for y in range(rows * 16)]
            planes[c][ys] = pic
            ties[c][ys] = pt
            inrange[c][ys] = pf
        if cfg.alpha:
            av = f.alpha[p]
            mx = 255 if cfg.alpha == 1 else 65535
            conv = (av * ((1 << depth) - 1) * 2 + mx) // (2 * mx)  # round((2^b - 1) a / max) (7.5.2)
            ys = [pl(y) for y in range(f.vsize[p])]
            alpha[ys] = conv[:f.vsize[p]]
    return planes + [alpha], ties, inrange


# ---------------------------------------------------------------------------
# Containers

def _box(t, *parts):
    body = b''.join(parts)
    return struct.pack('>I', 8 + len(body)) + t + body


def _full(t, v, flags, *parts):
    return _box(t, struct.pack('>I', v << 24 | flags), *parts)


def write_mov(path, frames, unit=1001, scale=24000, clap=None, pasp=None, entry_size=None):
    """QuickTime: one video track, a frame a sample; clap: the clean aperture's eight numbers (width N, D, height N, D,
    horizontal offset N, D, vertical offset N, D), pasp: a pixel aspect ratio (h, v), entry_size: the sample entry's
    width and height where they aren't the pictures'"""
    cfg = frames[0].cfg
    n, dur = len(frames), len(frames) * unit
    datas = [f.data for f in frames]
    extra = ((_box(b'pasp', struct.pack('>II', *pasp)) if pasp else b'') +
             (_box(b'clap', struct.pack('>8i', *clap)) if clap else b''))
    ew, eh = entry_size or (cfg.width, cfg.height)
    entry = _box(FOURCC[cfg.chroma], b'\0' * 6 + struct.pack('>H', 1) + b'\0' * 16 +
                 struct.pack('>HHIIIH', ew, eh, 0x480000, 0x480000, 0, 1) + b'\0' * 32 +
                 struct.pack('>Hh', 24, -1) + extra)
    stsd = _full(b'stsd', 0, 0, struct.pack('>I', 1), entry)
    stts = _full(b'stts', 0, 0, struct.pack('>III', 1, n, unit))
    stsc = _full(b'stsc', 0, 0, struct.pack('>IIII', 1, 1, n, 1))
    stsz = _full(b'stsz', 0, 0, struct.pack('>II', 0, n), b''.join(struct.pack('>I', len(d)) for d in datas))

    def moov(at):
        offs, o = [], at
        for d in datas:
            offs.append(o)
            o += len(d)
        stco = _full(b'stco', 0, 0, struct.pack('>I', n), b''.join(struct.pack('>I', x) for x in offs))
        stbl = _box(b'stbl', stsd, stts, stsc, stsz, stco)
        dinf = _box(b'dinf', _full(b'dref', 0, 0, struct.pack('>I', 1), _full(b'url ', 0, 1)))
        minf = _box(b'minf', _full(b'vmhd', 0, 1, b'\0' * 8), dinf, stbl)
        mdhd = _full(b'mdhd', 0, 0, struct.pack('>IIIIHH', 0, 0, scale, dur, 0, 0))
        hdlr = _full(b'hdlr', 0, 0, b'mhlr' + b'vide' + b'\0' * 12 + b'\0')
        matrix = struct.pack('>9I', 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000)
        ms = dur * 1000 // scale
        tkhd = _full(b'tkhd', 0, 3, struct.pack('>IIIII', 0, 0, 1, 0, ms) + b'\0' * 8 + struct.pack('>hhhH', 0, 0, 0, 0) +
                     matrix + struct.pack('>II', cfg.width << 16, cfg.height << 16))
        trak = _box(b'trak', tkhd, _box(b'mdia', mdhd, hdlr, minf))
        mvhd = _full(b'mvhd', 0, 0, struct.pack('>IIII', 0, 0, 1000, ms) + struct.pack('>IH', 0x10000, 0x100) +
                     b'\0' * 10 + matrix + b'\0' * 24 + struct.pack('>I', 2))
        return _box(b'moov', mvhd, trak)
    ftyp = _box(b'ftyp', b'qt  ', struct.pack('>I', 0x200), b'qt  ')
    at = len(ftyp) + len(moov(0)) + 8
    open(path, 'wb').write(ftyp + moov(at) + _box(b'mdat', b''.join(datas)))


def _ebml_id(i):
    return i.to_bytes((i.bit_length() + 7) // 8, 'big')


def _ebml_size(n):
    for k in range(1, 9):
        if n < (1 << (7 * k)) - 1:
            return ((1 << (7 * k)) | n).to_bytes(k, 'big')
    raise ValueError(n)


def _el(i, payload):
    if isinstance(payload, int):
        payload = payload.to_bytes(max(1, (payload.bit_length() + 7) // 8), 'big')
    elif isinstance(payload, str):
        payload = payload.encode()
    return _ebml_id(i) + _ebml_size(len(payload)) + payload


def write_mkv(path, frames, frame_ms=40, crop=None, display=None, pixel=None):
    """Matroska: V_PRORES (frames without frame_size and 'icpf', which they must be made with: cfg.stripped); crop:
    PixelCrop's left, top, right and bottom; display: DisplayWidth, DisplayHeight and DisplayUnit (None: not
    written, as for its default, pixels); pixel: PixelWidth and PixelHeight, if not the frames' own"""
    cfg = frames[0].cfg
    assert cfg.stripped
    ebml = _el(0x1A45DFA3, _el(0x4286, 1) + _el(0x42F7, 1) + _el(0x42F2, 4) + _el(0x42F3, 8) + _el(0x4282, 'matroska') +
               _el(0x4287, 4) + _el(0x4285, 2))
    info = _el(0x1549A966, _el(0x2AD7B1, 1000000) + _el(0x4D80, 'gvg tests') + _el(0x5741, 'gvg tests') +
               _el(0x4489, struct.pack('>f', float(len(frames) * frame_ms))))
    shown = b''
    if display:
        shown = _el(0x54B0, display[0]) + _el(0x54BA, display[1]) + (_el(0x54B2, display[2]) if display[2] is not None else b'')
    pw, ph = pixel or (cfg.width, cfg.height)
    video = _el(0xE0, _el(0xB0, pw) + _el(0xBA, ph) +
                (b''.join(_el(i, v) for i, v in zip((0x54CC, 0x54BB, 0x54DD, 0x54AA), crop)) if crop else b'') + shown)
    track = _el(0xAE, _el(0xD7, 1) + _el(0x73C5, 1) + _el(0x83, 1) + _el(0x86, 'V_PRORES') +
                _el(0x63A2, FOURCC[cfg.chroma]) + _el(0x23E383, frame_ms * 1000000) + video)
    tracks = _el(0x1654AE6B, track)
    blocks = b''.join(_el(0xA3, b'\x81' + struct.pack('>h', k * frame_ms) + b'\x80' + f.data) for k, f in enumerate(frames))
    cluster = _el(0x1F43B675, _el(0xE7, 0) + blocks)
    open(path, 'wb').write(ebml + _el(0x18538067, info + tracks + cluster))


def write_avi(path, frames, us=40000):
    """AVI: one video stream of the QuickTime fourcc, a frame a chunk, with an idx1"""
    cfg = frames[0].cfg

    def ck(t, d):
        return t + struct.pack('<I', len(d)) + d + (b'\0' if len(d) & 1 else b'')

    def lst(t, *parts):
        d = t + b''.join(parts)
        return b'LIST' + struct.pack('<I', len(d)) + d
    n, big = len(frames), max(len(f.data) for f in frames)
    fourcc = FOURCC[cfg.chroma]
    avih = struct.pack('<IIIIIIIIII4I', us, 0, 0, 0x10, n, 0, 1, big, cfg.width, cfg.height, 0, 0, 0, 0)
    strh = struct.pack('<4s4sIHHIIIIIIIIhhhh', b'vids', fourcc, 0, 0, 0, 0, us, 1000000, 0, n, big, 0xFFFFFFFF, 0,
                       0, 0, cfg.width, cfg.height)
    strf = struct.pack('<IiiHH4sIiiII', 40, cfg.width, cfg.height, 1, 24, fourcc, big, 0, 0, 0, 0)
    hdrl = lst(b'hdrl', ck(b'avih', avih), lst(b'strl', ck(b'strh', strh), ck(b'strf', strf)))
    movi, idx = b'', b''
    for f in frames:
        idx += b'00dc' + struct.pack('<III', 0x10, 4 + len(movi), len(f.data))
        movi += ck(b'00dc', f.data)
    body = b'AVI ' + hdrl + lst(b'movi', movi) + ck(b'idx1', idx)
    open(path, 'wb').write(b'RIFF' + struct.pack('<I', len(body)) + body)
