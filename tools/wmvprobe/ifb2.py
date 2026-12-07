# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Interlaced frame B macroblocks against distinguishable anchors: the I reference (ifp.py's flat blocks) and a P
picture whose macroblocks all have the vector (8, 0) (the first coded, the others skipped and predicted from it). The
B picture: every macroblock skipped and direct (flags 1 1) but the last, whose skip flag 0 is followed by the bits
under test. Measured layout so far (ifb_survey.py and the searches): skip flag; if skipped the direct flag; else
MBMODE (P's tables without four vectors), then for non-intra macroblocks the direct flag.

find() reads the last macroblock as a prediction from either anchor (F from the I picture, B from the P picture).
"""
import functools
import numpy as np
from numpy.lib.stride_tricks import sliding_window_view as win
import ifb as B, ifp as F, ifp_mode2 as M, ilab as I

N = F.MBW * F.MBH
LX, LY = F.MBW - 1, F.MBH - 1

MOVING = False

def p_bits():
    """Every macroblock intra, random DCs (a texture of its own; vectors all 0 for B's direct macroblocks); with MOVING,
    every macroblock the vector (8, 0) and a random DC in each block instead."""
    if MOVING:
        import lf_ifp4 as L4, json, os
        here = os.path.dirname(os.path.abspath(__file__))
        modes = {v: k for k, v in json.load(open(os.path.join(here, 'data', 'imbmode_codes.json')))['00'].items()}
        q63 = {v: k for k, v in json.load(open(os.path.join(here, 'data', 'icbp_codes.json')))['0'].items()}[63]
        rng = np.random.default_rng(10)
        s = F.p_header()
        for k in range(N):
            s += '0' + (modes['1mv+cbp frame'] + q63 + M.mvb((8, 0)) if k == 0 else modes['1mv0+cbp frame'] + q63)
            for _ in range(6):
                s += L4.LV[int(rng.integers(1, 5))] + str(int(rng.integers(2)))
        return s
    rng = np.random.default_rng(9)
    s = F.p_header()
    for _ in range(N):
        s += '0' + '10111' + '000'
        for k in range(6):
            s += F.dc_bits(F.LUMA if k < 4 else F.CHROMA, rng, 14)
    return s

def b_bits(test, pq=5, bfrac='1/2', **kw):
    return B.b_header(pq=pq, bfrac=bfrac, direct='00000', skip='00000', intcomp='0', bp4tab=0, **kw) + '11' * (N - 1) + '0' + test

@functools.lru_cache(maxsize=None)
def anchors():
    p, ref_u, ref = F.setup(1)
    fr, _ = I.decode(p, [ref_u, I.unit(p_bits())], F.W_, F.H_)
    return ref, fr[1]

@functools.lru_cache(maxsize=None)
def phases(which, rnd=0):
    ref, pp = anchors()
    return F._phases_of((ref if which == 'F' else pp)[0], rnd)

def decode(test, pad='0', **kw):
    p, ref_u, ref = F.setup(1)
    fr, _ = I.decode(p, [ref_u, I.unit(p_bits()), I.unit(b_bits(test, **kw) + pad * 16)], F.W_, F.H_)
    return fr[1] if len(fr) == 3 else None

def pred(which, mv, rnd=0):
    ph = phases(which, rnd)[(mv[0] & 3, mv[1] & 3)]
    x, y = LX * 16 + (mv[0] >> 2) + 40, LY * 16 + (mv[1] >> 2) + 40
    return ph[y:y + 16, x:x + 16]

def find(f, reach=20):
    """[(F|B, vector)] whose prediction is the last macroblock's luma."""
    if f is None or (f[0].max() == 0 and f[1].max() == 0):
        return None
    mb = F.mb_of(f, LX, LY)
    out = []
    for which in 'FB':
        for (fx, fy), ph in phases(which).items():
            a = ph[LY * 16 + 40 - reach:LY * 16 + 40 + reach + 16, LX * 16 + 40 - reach:LX * 16 + 40 + reach + 16]
            hit = (win(a, (16, 16)) == mb).all(axis=(2, 3))
            for j, i in zip(*np.nonzero(hit)):
                out.append((which, (int((i - reach) * 4 + fx), int((j - reach) * 4 + fy))))
    return out

def interp(f, fwd, bwd):
    """Whether the last macroblock is the average (rounded up) of the two predictions."""
    if f is None:
        return False
    return np.array_equal(F.mb_of(f, LX, LY), (pred('F', fwd) + pred('B', bwd) + 1) >> 1)

@functools.lru_cache(maxsize=None)
def fphases(which, par, rnd=0):
    ref, pp = anchors()
    return F._phases_of((ref if which == 'F' else pp)[0][par::2], rnd)

def fpred(which, mv, b, x0=None, w=16, rnd=0):
    """Field b's lines (8) of the last macroblock (or a w-wide part at x0) predicted by a field vector ('split')."""
    x0 = LX * 16 if x0 is None else x0
    y0 = LY * 16
    line = y0 + b + (mv[1] >> 2)
    ph = fphases(which, line & 1, rnd)[(mv[0] & 3, mv[1] & 3)]
    x, y = x0 + (mv[0] >> 2) + 40, (line >> 1) + 40
    return ph[y:y + 8, x:x + w]

def fields_are(f, top, bottom):
    """top, bottom: (which, vector) or a list of two such to average."""
    if f is None:
        return False
    mb = F.mb_of(f, LX, LY)
    for b, spec in ((0, top), (1, bottom)):
        if isinstance(spec, list):
            p = (fpred(spec[0][0], spec[0][1], b) + fpred(spec[1][0], spec[1][1], b) + 1) >> 1
        else:
            p = fpred(spec[0], spec[1], b)
        if not np.array_equal(mb[b::2], p):
            return False
    return True