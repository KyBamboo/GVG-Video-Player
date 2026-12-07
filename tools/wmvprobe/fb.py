# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Hand-built interlaced field B pictures (FCM 11) for the probes: two I/I pairs of flat random blocks as the anchors
(each field its own texture), then a B/B pair; Windows shows the earlier anchor, the B pair, the later anchor.

The B field's header as hypothesised (general knowledge; the probes check it), with the entry point's EXTENDED_MV,
DQUANT and VSTRANSFORM off: PQINDEX [HALFQP], MVMODE (as P's, no intensity compensation), FORWARDMB plane, MBMODETAB (3),
IMVTAB (3), ICBPTAB (3), [4MVBPTAB (2)], TRANSACFRM, TRANSDCTAB. The pair's header: FPTYPE 100, TFF, RFF, RNDCTRL,
UVSAMP, BFRACTION.
"""
import functools
import numpy as np
from numpy.lib.stride_tricks import sliding_window_view as win
import ilab as I, ifp as F, flab as FL, fp as P, ifb as B

ub = I.ub
W_, H_, MBW, MBH, FW, FH = P.W_, P.H_, P.MBW, P.MBH, P.FW, P.FH
SEEDS = (2, 3, 4, 5)  # the earlier anchor's top and bottom fields, the later one's

REFDIST = 0  # the later anchor's REFDIST (its pair's header)

def anchor(s0, s1, refdist=0):
    return FL.unit(FL.pair_head('I/I', refdist=refdist) + P.ref_bits(s0), P.ref_bits(s1))

def b_head(pq=5, mvmode='1mv', fwd='00000', mbmodetab=0, imvtab=0, icbptab=0, bp4tab=0, ac='0', dc='0', mvmode_bits=None):
    s = I.pq_bits(pq)
    s += mvmode_bits if mvmode_bits is not None else (P.MVMODE if pq <= 12 else P.MVMODE_HI)[mvmode][:3]
    s += fwd + ub(mbmodetab, 3) + ub(imvtab, 3) + ub(icbptab, 3) + (ub(bp4tab, 2) if mvmode == 'mixed' else '') + ac + dc
    return s

def decode(f1, f2, bfrac='1/2', tff=1, rnd=0, pad='0', kind='B/B'):
    """Windows' output of the B pair (the second of three frames shown), or None."""
    u = FL.unit(FL.pair_head(kind, tff=tff, rnd=rnd, bfrac=B.BFRAC[bfrac]) + f1 + pad * 16, f2 + pad * 16)
    fr, fails = I.decode(P.priv(), [anchor(*SEEDS[:2]), anchor(*SEEDS[2:], refdist=REFDIST), u], W_, H_)
    return fr[1] if len(fr) == 3 else None

@functools.lru_cache(maxsize=None)
def refs():
    """The four anchor fields as Windows decodes them: 'F0' 'F1' the earlier anchor's top and bottom, 'B0' 'B1' the
    later one's."""
    fr, fails = I.decode(P.priv(), [anchor(*SEEDS[:2]), anchor(*SEEDS[2:])], W_, H_)
    return {'F0': P.field_of(fr[0], 0), 'F1': P.field_of(fr[0], 1), 'B0': P.field_of(fr[1], 0), 'B1': P.field_of(fr[1], 1)}

@functools.lru_cache(maxsize=None)
def phases(name, rnd=0):
    return F._phases_of(refs()[name], rnd)

def find(pf, mx, my, parity, reach=20, n=16, block=None, names=('F0', 'F1', 'B0', 'B1')):
    """[(reference field, vector)] whose prediction is the B field's macroblock; the vector less the other parity's
    half line (+2 for a bottom field from a top one, -2 the other way)."""
    x0, y0 = mx * 16, my * 16
    if block is not None:
        x0, y0, n = x0 + (block & 1) * 8, y0 + (block >> 1) * 8, 8
    mb = pf[y0:y0 + n, x0:x0 + n]
    out = []
    for name in names:
        off = 0 if int(name[1]) == parity else (2 if parity else -2)
        for (fx, fy), ph in phases(name).items():
            a = ph[y0 + 40 - reach:y0 + 40 + reach + n, x0 + 40 - reach:x0 + 40 + reach + n]
            hit = (win(a, (n, n)) == mb).all(axis=(2, 3))
            for j, i in zip(*np.nonzero(hit)):
                out.append((name, ((int(i) - reach) * 4 + fx, (int(j) - reach) * 4 + fy - off)))
    return sorted(out)

def find_avg(pf, mx, my, parity, a, b, reach=0):
    """Whether the macroblock is the average (rounded up) of two predictions a and b, each (name, vector)."""
    def pred(name, v):
        off = 0 if int(name[1]) == parity else (2 if parity else -2)
        v = (v[0], v[1] + off)
        ph = phases(name)[(v[0] & 3, v[1] & 3)]
        x, y = mx * 16 + (v[0] >> 2) + 40, my * 16 + (v[1] >> 2) + 40
        return ph[y:y + 16, x:x + 16]
    return np.array_equal(pf[my * 16:my * 16 + 16, mx * 16:mx * 16 + 16], (pred(*a) + pred(*b) + 1) >> 1)
