# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Hand-built interlaced field P pictures (FCM 11) for the probes: an I/P pair (flab.py) whose I field, the first (top),
is a reference of random flat blocks, and whose P field, the second (bottom), holds the bits under test.

The P field's header as hypothesised (general knowledge of the format; the encoder's fields read consistently with it,
and the walkers' results are what check it), with the entry point's EXTENDED_MV, DQUANT and VSTRANSFORM off:
  PQINDEX [HALFQP], NUMREF, [REFFIELD (NUMREF 0)], MVMODE (as progressive: [MVMODE2, INTCOMPFIELD, LUMSCALE1, LUMSHIFT1,
  [LUMSCALE2, LUMSHIFT2]]), MBMODETAB (3), IMVTAB (2, or 3 with NUMREF 1), ICBPTAB (3), [4MVBPTAB (2), mixed vectors],
  TRANSACFRM, TRANSDCTAB.

Fields of 96 x 96 (6 x 6 macroblocks): the frame is 96 x 192.
"""
import functools
import numpy as np
from numpy.lib.stride_tricks import sliding_window_view as win
import ilab as I, ifp as F, flab as FL

ub = I.ub
W_, H_ = 96, 192
MBW, MBH = 6, 6
FW, FH = 96, 96
MVMODE = {'1mv': '1', 'mixed': '01', '1mv-hpel': '001', 'hpel-bilin': '0000', 'ic': '0001'}
MVMODE_HI = {'hpel-bilin': '1', '1mv': '01', '1mv-hpel': '001', 'mixed': '0000', 'ic': '0001'}

@functools.lru_cache(maxsize=None)
def priv(loop=0):
    return I.priv(W_, H_, loop=loop)

@functools.lru_cache(maxsize=None)
def ref_bits(seed=1):
    """The I field: flat random blocks; seeds of 100 and up a random textured one (ffuzz.py's, AC everywhere)."""
    if seed >= 100:
        import ffuzz
        g = ffuzz.FGen(W_, H_, seed)
        g.pq_fixed = 4
        return g.i_field(0)
    return FL.i_field(np.random.default_rng(seed), MBW, MBH)

def p_head(pq=5, numref=0, reffield=0, mvmode='1mv', ic=None, mbmodetab=0, imvtab=0, icbptab=0, bp4tab=0, ac='0', dc='0'):
    s = I.pq_bits(pq) + str(numref) + ('' if numref else str(reffield))
    tab = MVMODE if pq <= 12 else MVMODE_HI
    s += tab[mvmode]
    four = mvmode == 'mixed'
    if mvmode == 'ic':
        m2, field, scales = ic
        s += tab[m2] + field + ''.join(ub(v, 6) for v in scales)
        four = m2 == 'mixed'
    s += ub(mbmodetab, 3) + ub(imvtab, 3 if numref else 2) + ub(icbptab, 3) + (ub(bp4tab, 2) if four else '') + ac + dc
    return s

def decode(pbits, seed=1, pad='0', tff=1, rnd=0, loop=0):
    """Windows' output frame of the pair (or None)."""
    u = FL.unit(FL.pair_head('I/P', tff=tff, rnd=rnd) + ref_bits(seed), pbits + pad * 16)
    fr, fails = I.decode(priv(loop), [u], W_, H_)
    return fr[0] if fr else None

SEEDS2 = (2, 3, 1)  # NUMREF 1: the I/I frame's two fields, then the I/P frame's I field

def decode2(pbits, pad='0', tff=1, rnd=0, loop=0, seeds=SEEDS2, refdist=0):
    """Two frames: an I/I pair, then the I/P pair; the P field (the second frame's bottom) can read the I field above it
    (the other parity, the closer) and the first frame's bottom field (the same parity). (frame 0, frame 1) or None."""
    u0 = FL.unit(FL.pair_head('I/I', tff=tff) + ref_bits(seeds[0]), ref_bits(seeds[1]))
    u1 = FL.unit(FL.pair_head('I/P', tff=tff, rnd=rnd, refdist=refdist) + ref_bits(seeds[2]), pbits + pad * 16)
    fr, fails = I.decode(priv(loop), [u0, u1], W_, H_)
    return (fr[0], fr[1]) if len(fr) == 2 else None

@functools.lru_cache(maxsize=None)
def ref2(which, seeds=SEEDS2, plane=0):
    """NUMREF 1's references as Windows decodes them: 'opp' the second frame's I field (top), 'same' the first frame's
    bottom field."""
    u0 = FL.unit(FL.pair_head('I/I') + ref_bits(seeds[0]), ref_bits(seeds[1]))
    u1 = FL.unit(FL.pair_head('I/I') + ref_bits(seeds[2]), ref_bits(seeds[2]))
    fr, fails = I.decode(priv(), [u0, u1], W_, H_)
    return field_of(fr[1], 0, plane) if which == 'opp' else field_of(fr[0], 1, plane)

@functools.lru_cache(maxsize=None)
def phases2(which, rnd=0):
    return F._phases_of(ref2(which), rnd)

def find2(pf, mx, my, reach=20, n=16, rnd=0, block=None):
    """[(which, vector)] whose prediction is the macroblock; the vector less the other field's (0, 2) for 'opp'."""
    x0, y0 = mx * 16, my * 16
    if block is not None:
        x0, y0, n = x0 + (block & 1) * 8, y0 + (block >> 1) * 8, 8
    mb = pf[y0:y0 + n, x0:x0 + n]
    out = []
    for which in ('opp', 'same'):
        for (fx, fy), ph in phases2(which, rnd).items():
            a = ph[y0 + 40 - reach:y0 + 40 + reach + n, x0 + 40 - reach:x0 + 40 + reach + n]
            hit = (win(a, (n, n)) == mb).all(axis=(2, 3))
            for j, i in zip(*np.nonzero(hit)):
                v = ((int(i) - reach) * 4 + fx, (int(j) - reach) * 4 + fy)
                out.append((which, (v[0], v[1] - 2) if which == 'opp' else v))
    return sorted(out)

@functools.lru_cache(maxsize=None)
def wide_phase(which, fx, fy, rnd=0):
    """One quarter-pel phase of a NUMREF 1 reference ('opp', 'same'), padded by 320 samples (edges repeated)."""
    src = np.pad(ref2(which).astype(np.int64), 320, mode='edge')
    return _phase_of(src, fx, fy, rnd)

def _phase_of(src, fx, fy, rnd):
    if not fx and not fy:
        return src
    B = F.BICUBIC
    if not fx or not fy:
        f = fx or fy
        c = B[f]
        r = (8 if f == 2 else 32) - (rnd if fx else 1 - rnd)
        sh = 4 if f == 2 else 6
        ax = 1 if fx else 0
        acc = sum(c[k] * np.roll(src, -(k - 1), axis=ax) for k in range(4))
        return np.clip((acc + r) >> sh, 0, 255)
    shifts = [0, 5, 1, 5]
    sh = (shifts[fx] + shifts[fy]) >> 1
    r = (1 << (sh - 1)) + rnd - 1
    cv, ch = B[fy], B[fx]
    mid = (sum(cv[k] * np.roll(src, -(k - 1), axis=0) for k in range(4)) + r) >> sh
    acc = sum(ch[k] * np.roll(mid, -(k - 1), axis=1) for k in range(4))
    return np.clip((acc + 64 - rnd) >> 7, 0, 255)

def predict2(which, v, mx, my, n=16):
    """The prediction of macroblock (mx, my) from a NUMREF 1 reference by vector v (the other parity's half line added)."""
    vy = v[1] + 2 if which == 'opp' else v[1]
    vx = v[0]
    ph = wide_phase(which, vx & 3, vy & 3)
    x, y = mx * 16 + (vx >> 2) + 320, my * 16 + (vy >> 2) + 320
    return ph[y:y + n, x:x + n]

def broken(f):
    return f is None or (f[0].max() == 0 and f[1].max() == 0)

def field_of(f, parity, plane=0):
    return f[plane][parity::2].astype(np.int64)

@functools.lru_cache(maxsize=None)
def ref_field(seed=1, plane=0):
    """The I field as Windows decodes it (the top field of an I/I pair of it twice)."""
    u = FL.unit(FL.pair_head('I/I') + ref_bits(seed), ref_bits(seed))
    fr, fails = I.decode(priv(), [u], W_, H_)
    return field_of(fr[0], 0, plane)

@functools.lru_cache(maxsize=None)
def phases(seed=1, rnd=0):
    return F._phases_of(ref_field(seed), rnd)

def bilinear(plane, x, y, cx, cy, w, h, rnd=0):
    """A chroma block's bilinear prediction (quarter pels), edges repeated."""
    P = 20
    src = np.pad(plane.astype(np.int64), P, mode='edge')
    sx, sy = x + (cx >> 2) + P, y + (cy >> 2) + P
    fx, fy = (cx & 3) * 2, (cy & 3) * 2
    a = src[sy:sy + h + 1, sx:sx + w + 1]
    return ((8 - fx) * (8 - fy) * a[:h, :w] + fx * (8 - fy) * a[:h, 1:w + 1] + (8 - fx) * fy * a[1:h + 1, :w] + fx * fy * a[1:h + 1, 1:w + 1] + 32 - 4 * rnd) >> 6

def find_chroma(f, mx, my, parity=1, seed=1, rnd=0, reach=24, n=8, x0=None, y0=None):
    """The chroma vectors (quarter pels) whose bilinear prediction from the reference field's chroma is the P field's
    chroma block of the macroblock (both planes)."""
    x0 = mx * 8 if x0 is None else x0
    y0 = my * 8 if y0 is None else y0
    u = field_of(f, parity, 1)[y0:y0 + n, x0:x0 + n]
    v = field_of(f, parity, 2)[y0:y0 + n, x0:x0 + n]
    ru, rv = ref_field(seed, 1), ref_field(seed, 2)
    out = []
    for cy in range(-reach, reach + 1):
        for cx in range(-reach, reach + 1):
            if np.array_equal(bilinear(ru, x0, y0, cx, cy, n, n, rnd), u) and np.array_equal(bilinear(rv, x0, y0, cx, cy, n, n, rnd), v):
                out.append((cx, cy))
    return out

def find_global(pf, seed=1, rnd=0, reach=2):
    """The vectors (quarter pels) by which the whole P field is the reference field moved, exactly."""
    out = []
    for (fx, fy), ph in phases(seed, rnd).items():
        for iy in range(-reach, reach + 1):
            for ix in range(-reach, reach + 1):
                a = ph[40 + iy:40 + iy + FH, 40 + ix:40 + ix + FW]
                if np.array_equal(a, pf):
                    out.append((ix * 4 + fx, iy * 4 + fy))
    return out

def find_at(pf, mx, my, seed=1, rnd=0, reach=20, n=16, block=None):
    """The vectors whose prediction from the reference field is the field's macroblock (mx, my) (or its 8 x 8 block)."""
    x0, y0 = mx * 16, my * 16
    if block is not None:
        x0, y0, n = x0 + (block & 1) * 8, y0 + (block >> 1) * 8, 8
    mb = pf[y0:y0 + n, x0:x0 + n]
    out = []
    for (fx, fy), ph in phases(seed, rnd).items():
        a = ph[y0 + 40 - reach:y0 + 40 + reach + n, x0 + 40 - reach:x0 + 40 + reach + n]
        hit = (win(a, (n, n)) == mb).all(axis=(2, 3))
        for j, i in zip(*np.nonzero(hit)):
            out.append(((int(i) - reach) * 4 + fx, (int(j) - reach) * 4 + fy))
    return sorted(out)
