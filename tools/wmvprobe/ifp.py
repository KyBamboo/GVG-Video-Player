# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Hand-built interlaced frame P pictures (FCM 10) for the walkers: a reference I picture of random flat blocks, a P
picture whose macroblocks are all skipped but one holding the bits under test, and a model of motion compensation to
read the output against: for each vector, the prediction (quarter pels, bicubic, as vc1.c's mc_luma).

The P header as hypothesised (general knowledge of the format; each walker's results are what check it), with the
entry point's EXTENDED_MV, DQUANT and VSTRANSFORM off:
  FCM 10, PTYPE 0, TFF, RFF, RNDCTRL, UVSAMP, PQINDEX [HALFQP], 4MVSWITCH, INTCOMP, SKIPMB plane, MBMODETAB (2),
  IMVTAB (2), ICBPTAB (3), 2MVBPTAB (2), [4MVBPTAB (2)], TRANSACFRM, TRANSDCTAB.
"""
import functools
import numpy as np
import ilab as I

ub = I.ub
W_, H_ = 96, 96
MBW, MBH = 6, 6
MX, MY = 2, 2
BICUBIC = [(0, 0, 0, 0), (-4, 53, 18, -3), (-1, 9, 9, -1), (-3, 18, 53, -4)]

def dc_bits(table, rng, span):
    m = int(rng.integers(0, span))
    return table[m] + ('' if m == 0 else ('1' if rng.integers(2) else '0'))

LUMA = {v: k for k, v in I.A.D['luma0']['codes'].items()}
CHROMA = {v: k for k, v in I.A.D['chroma0']['codes'].items()}

def ref_bits(seed=1, span=14, w=W_, h=H_):
    """An interlaced frame I picture of flat blocks: random DC differences, no AC, every macroblock by frame."""
    rng = np.random.default_rng(seed)
    s = I.frame_head('I') + I.pq_bits(5, 0) + '00000' + '00000' + '0' + '0' + '0'
    for _ in range((w // 16) * (h // 16)):
        s += '0' + '1' + '0'
        for _b in range(4):
            s += dc_bits(LUMA, rng, span)
        for _b in range(2):
            s += dc_bits(CHROMA, rng, span)
    return s

@functools.lru_cache(maxsize=None)
def setup(seed=1, w=W_, h=H_):
    """(private data, the reference's unit, Windows' decoding of it). Seeds of 100 and up: a textured reference, a random
    interlaced I picture of ifuzz.py (macroblocks by frame, AC everywhere), for measuring vertical detail."""
    p = I.priv(w, h)
    if seed >= 100:
        import ifuzz
        g = ifuzz.IGen(w, h, seed, field=0)
        g.pq_fixed = 4
        u = I.unit(g.i_frame())
    else:
        u = I.unit(ref_bits(seed, w=w, h=h))
    f, fails = I.decode(p, [u], w, h)
    return p, u, f[0]

def p_header(pq=5, four=0, intcomp=0, mbmodetab=0, mvtab=0, cbptab=0, bp2tab=0, bp4tab=0, skip='00000', ac='0', dc='0', rnd=0):
    s = '10' + '0' + '00' + str(rnd) + '0' + I.pq_bits(pq) + str(four) + str(intcomp) + skip
    s += ub(mbmodetab, 2) + ub(mvtab, 2) + ub(cbptab, 3) + ub(bp2tab, 2) + (ub(bp4tab, 2) if four else '') + ac + dc
    return s

def p_frame(bits, seed=1, pad='0', mx=MX, my=MY, w=W_, h=H_, **hdr):
    """Windows' output of the P picture with the macroblock at (mx, my) holding bits, the others skipped (raw skip flags)."""
    p, ref_u, ref = setup(seed, w, h)
    k = my * (w // 16) + mx
    n = (w // 16) * (h // 16)
    s = p_header(**hdr) + '1' * k + '0' + bits + '1' * (2 * (n - k - 1))
    fr, fails = I.decode(p, [ref_u, I.unit(s + pad * 16)], w, h)
    return fr[1] if len(fr) > 1 else None

def broken(f):
    return f is None or (f[0].max() == 0 and f[1].max() == 0)

@functools.lru_cache(maxsize=None)
def phases(seed=1, rnd=0, plane=0, w=W_, h=H_):
    """The reference's luma interpolated at each quarter-pel phase (fx, fy): arrays padded by 40 samples, edges
    repeated."""
    ref = setup(seed, w, h)[2][plane].astype(np.int64)
    P = 40
    src = np.pad(ref, P, mode='edge')
    out = {}
    for fy in range(4):
        for fx in range(4):
            if not fx and not fy:
                out[(fx, fy)] = src
            elif not fx or not fy:
                f = fx or fy
                c = BICUBIC[f]
                r = (8 if f == 2 else 32) - (rnd if fx else 1 - rnd)
                sh = 4 if f == 2 else 6
                ax = 1 if fx else 0
                acc = sum(c[k] * np.roll(src, -(k - 1), axis=ax) for k in range(4))
                out[(fx, fy)] = np.clip((acc + r) >> sh, 0, 255)
            else:
                shifts = [0, 5, 1, 5]
                sh = (shifts[fx] + shifts[fy]) >> 1
                r = (1 << (sh - 1)) + rnd - 1
                cv, ch = BICUBIC[fy], BICUBIC[fx]
                mid = (sum(cv[k] * np.roll(src, -(k - 1), axis=0) for k in range(4)) + r) >> sh
                acc = sum(ch[k] * np.roll(mid, -(k - 1), axis=1) for k in range(4))
                out[(fx, fy)] = np.clip((acc + 64 - rnd) >> 7, 0, 255)
    return out

def predict(mv, x0, y0, wd=16, ht=16, seed=1, rnd=0, w=W_, h=H_):
    """The luma prediction of a wd x ht block at (x0, y0) by vector mv (quarter pels), frame lines."""
    ph = phases(seed, rnd, 0, w, h)[(mv[0] & 3, mv[1] & 3)]
    x, y = x0 + (mv[0] >> 2) + 40, y0 + (mv[1] >> 2) + 40
    return ph[y:y + ht, x:x + wd]

def field_predict(mv, x0, y0, bottom, wd=16, ht=8, seed=1, rnd=0, w=W_, h=H_):
    """A field's prediction (ifp_fieldmv.py): field lines of the block at frame (x0, y0); the vector's whole frame lines
    (y >> 2) pick the reference line, and so its field, its quarters (y & 3) a quarter of that field's lines."""
    ref = setup(seed, w, h)[2][0].astype(np.int64)
    line = y0 + bottom + (mv[1] >> 2)
    par = line & 1
    key = ('field', par, rnd, seed)
    cache = _field_cache.setdefault(key, None)
    if cache is None:
        cache = _field_cache[key] = _phases_of(ref[par::2], rnd)
    ph = cache[(mv[0] & 3, mv[1] & 3)]
    x, y = x0 + (mv[0] >> 2) + 40, (line >> 1) + 40
    return ph[y:y + ht, x:x + wd]

_field_cache = {}

def _phases_of(plane, rnd):
    P = 40
    src = np.pad(plane.astype(np.int64), P, mode='edge')
    out = {}
    for fy in range(4):
        for fx in range(4):
            if not fx and not fy:
                out[(fx, fy)] = src
            elif not fx or not fy:
                f = fx or fy
                c = BICUBIC[f]
                r = (8 if f == 2 else 32) - (rnd if fx else 1 - rnd)
                sh = 4 if f == 2 else 6
                ax = 1 if fx else 0
                acc = sum(c[k] * np.roll(src, -(k - 1), axis=ax) for k in range(4))
                out[(fx, fy)] = np.clip((acc + r) >> sh, 0, 255)
            else:
                shifts = [0, 5, 1, 5]
                sh = (shifts[fx] + shifts[fy]) >> 1
                r = (1 << (sh - 1)) + rnd - 1
                cv, ch = BICUBIC[fy], BICUBIC[fx]
                mid = (sum(cv[k] * np.roll(src, -(k - 1), axis=0) for k in range(4)) + r) >> sh
                acc = sum(ch[k] * np.roll(mid, -(k - 1), axis=1) for k in range(4))
                out[(fx, fy)] = np.clip((acc + 64 - rnd) >> 7, 0, 255)
    return out

def mb_of(f, mx=MX, my=MY):
    return f[0][my * 16:my * 16 + 16, mx * 16:mx * 16 + 16].astype(np.int64)

def find_mv(f, mx=MX, my=MY, reach=36, seed=1, rnd=0, block=None):
    """The frame vectors (quarter pels, whole part within reach pels) whose prediction is the macroblock (or its 8 x 8
    block 0-3) exactly."""
    if broken(f):
        return []
    x0, y0, n = mx * 16, my * 16, 16
    if block is not None:
        x0, y0, n = x0 + (block & 1) * 8, y0 + (block >> 1) * 8, 8
    mb = f[0][y0:y0 + n, x0:x0 + n].astype(np.int64)
    out = []
    from numpy.lib.stride_tricks import sliding_window_view as win
    for (fx, fy), ph in phases(seed, rnd).items():
        a = ph[y0 + 40 - reach:y0 + 40 + reach + n, x0 + 40 - reach:x0 + 40 + reach + n]
        hit = (win(a, (n, n)) == mb).all(axis=(2, 3))
        for j, i in zip(*np.nonzero(hit)):
            out.append(((i - reach) * 4 + fx, (j - reach) * 4 + fy))
    return sorted(out)

def find_field_mvs(f, mx=MX, my=MY, reach=36, seed=1, rnd=0):
    """For each field of the macroblock (top, bottom): the vectors from the reference's same field that give its lines."""
    out = []
    from numpy.lib.stride_tricks import sliding_window_view as win
    for bottom in (0, 1):
        lines = f[0][my * 16 + bottom:my * 16 + 16:2, mx * 16:mx * 16 + 16].astype(np.int64)
        ref = setup(seed)[2][0]
        key = ('field', bottom, rnd)
        if _field_cache.get(key) is None:
            _field_cache[key] = _phases_of(ref[bottom::2], rnd)
        got = []
        for (fx, fy), ph in _field_cache[key].items():
            a = ph[my * 8 + 40 - reach:my * 8 + 40 + reach + 8, mx * 16 + 40 - reach:mx * 16 + 40 + reach + 16]
            hit = (win(a, (8, 16)) == lines).all(axis=(2, 3))
            for j, i in zip(*np.nonzero(hit)):
                got.append(((i - reach) * 4 + fx, (j - reach) * 4 + fy))
        out.append(sorted(got))
    return out
