# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The chroma of a four-vector macroblock in a P field with two references (fp.py's two frames over textured fields,
NUMREF 1, mixed vectors): the macroblock (2, 2) four vectors, each block naming either reference, intra all round; each
block's reference and vector read from the luma, and every (reference, chroma vector) whose bilinear prediction is the
chroma.

  python fp_chroma4.py [N]          saves data/fp_chroma4.json
"""
import functools, json, os, sys
import numpy as np
from numpy.lib.stride_tricks import sliding_window_view as win
import fp as P, fp_pred as FP, fp_pred2 as F2, fp_scale as S, ifp_mode2 as M2

HERE = os.path.dirname(os.path.abspath(__file__))
N = P.MBW * P.MBH
SEEDS = (102, 103, 101)
MODES = {v.split(' (')[0]: k for k, v in json.load(open(os.path.join(HERE, 'data', 'fmbmode_codes.json')))['mixed0'].items()}
BP4 = {v: k for k, v in M2.BPT['4mv0'].items()}
INTRA = MODES['intra'] + '0' + FP.FM.I.ZL * 4 + FP.FM.I.ZC * 2
TX, TY = 2, 2

@functools.lru_cache(maxsize=None)
def ref(which, plane):
    return P.ref2(which, SEEDS, plane)

@functools.lru_cache(maxsize=None)
def phases(which):
    return P.F._phases_of(ref(which, 0), 0)

def block_hits(pf, n, reach=12):
    x0, y0 = TX * 16 + (n & 1) * 8, TY * 16 + (n >> 1) * 8
    blk = pf[y0:y0 + 8, x0:x0 + 8]
    out = []
    for which in ('opp', 'same'):
        off = 2 if which == 'opp' else 0
        for (fx, fy), ph in phases(which).items():
            a = ph[y0 + 40 - reach:y0 + 40 + reach + 8, x0 + 40 - reach:x0 + 40 + reach + 8]
            hit = (win(a, (8, 8)) == blk).all(axis=(2, 3))
            for j, i in zip(*np.nonzero(hit)):
                out.append((which, ((int(i) - reach) * 4 + fx, (int(j) - reach) * 4 + fy - off)))
    return out

def chroma_hits(f, reach=12):
    u, v = P.field_of(f, 1, 1)[TY * 8:TY * 8 + 8, TX * 8:TX * 8 + 8], P.field_of(f, 1, 2)[TY * 8:TY * 8 + 8, TX * 8:TX * 8 + 8]
    out = []
    for which in ('opp', 'same'):
        off = 2 if which == 'opp' else 0
        ru, rv = ref(which, 1), ref(which, 2)
        for cy in range(-reach, reach + 1):
            for cx in range(-reach, reach + 1):
                if np.array_equal(P.bilinear(ru, TX * 8, TY * 8, cx, cy + off, 8, 8), u) and np.array_equal(P.bilinear(rv, TX * 8, TY * 8, cx, cy + off, 8, 8), v):
                    out.append((which, (cx, cy)))
    return out

def trial(rng):
    flags = [int(rng.integers(2)) for _ in range(4)]
    vecs = [FP.mv(rng, 8) for _ in range(4)]
    s = P.p_head(numref=1, mvmode='mixed', mbmodetab=0, imvtab=0, bp4tab=0)
    for k in range(N):
        xy = (k % P.MBW, k // P.MBW)
        if xy == (TX, TY):
            s += MODES['4mv'] + BP4[15] + ''.join(F2.mv2_bits(v, fl) for v, fl in zip(vecs, flags))
        else:
            s += INTRA
    r = P.decode2(s, seeds=SEEDS)
    if r is None or P.broken(r[1]):
        return None
    pf = P.field_of(r[1], 1)
    blocks = [block_hits(pf, n) for n in range(4)]
    return {'blocks': blocks, 'chroma': chroma_hits(r[1])}

if __name__ == '__main__':
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 30
    rng = np.random.default_rng(70)
    out = []
    for k in range(n):
        r = trial(rng)
        print(r, flush=True)
        if r:
            out.append(r)
    json.dump(out, open(os.path.join(HERE, 'data', 'fp_chroma4.json'), 'w'), indent=0)
