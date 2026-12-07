# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Vector prediction in interlaced frame B pictures, measured over ifb2.py's anchors (direct vectors there are 0): the
macroblocks above left, above, above right and left of the one under test (2, 2) are random kinds (forward or backward
one-vector, direct skipped, intra), the rest direct and skipped; each one's vector read from the output, the one under
test predicted only (mode 1mv0+cbp, only Cr coded), forward or backward. Saved for fitting: data/ifb_pred.json.

  python ifb_pred.py N
"""
import json, os, sys
import numpy as np
from numpy.lib.stride_tricks import sliding_window_view as win
import ifb as B, ifb2 as X, ifp as F, ifp_mode2 as M, ilab as I

HERE = os.path.dirname(os.path.abspath(__file__))
MODES = {v: k for k, v in json.load(open(os.path.join(HERE, 'data', 'imbmode_codes.json')))['00'].items()}
Q = {v: k for k, v in json.load(open(os.path.join(HERE, 'data', 'icbp_codes.json')))['0'].items()}
N = F.MBW * F.MBH
TX, TY = 2, 2

def find_at(f, mx, my, reach=16):
    mb = F.mb_of(f, mx, my)
    out = []
    for which in 'FB':
        for (fx, fy), ph in X.phases(which).items():
            a = ph[my * 16 + 40 - reach:my * 16 + 40 + reach + 16, mx * 16 + 40 - reach:mx * 16 + 40 + reach + 16]
            hit = (win(a, (16, 16)) == mb).all(axis=(2, 3))
            for j, i in zip(*np.nonzero(hit)):
                out.append((which, (int((i - reach) * 4 + fx), int((j - reach) * 4 + fy))))
    return out

def mv(rng):
    while True:
        v = (int(rng.integers(-10, 11)), int(rng.integers(-10, 11)))
        if v != (0, 0):
            return v

def config(rng, test_dir):
    lay = {(x, TY - 1): 'fbdx'[int(rng.integers(4))] for x in (TX - 1, TX, TX + 1)}
    lay[(TX - 1, TY)] = 'fbdx'[int(rng.integers(4))]
    s = B.b_header(direct='00000', skip='00000', intcomp='0', bp4tab=0)
    for k in range(N):
        xy = (k % F.MBW, k // F.MBW)
        kind = lay.get(xy, 'd')
        if xy == (TX, TY):
            s += '0' + MODES['1mv0+cbp frame'] + '0' + ('10' if test_dir == 'F' else '0') + Q[1] + M.DC3
        elif kind == 'd':
            s += '11'
        elif kind == 'x':
            s += '0' + MODES['intra'] + '000' + I.ZL * 4 + I.ZC * 2
        else:
            s += '0' + MODES['1mv'] + '0' + ('10' if kind == 'f' else '0') + M.mvb(mv(rng))
    p, ref_u, ref = F.setup(1)
    fr, _ = I.decode(p, [ref_u, I.unit(X.p_bits()), I.unit(s)], F.W_, F.H_)
    return lay, (fr[1] if len(fr) == 3 else None)

if __name__ == '__main__':
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 40
    rng = np.random.default_rng(4)
    out = []
    for k in range(n):
        d = 'FB'[k % 2]
        lay, f = config(rng, d)
        if f is None:
            continue
        rec = {'%d,%d' % xy: [kd, find_at(f, *xy) if kd in 'fbd' else []] for xy, kd in lay.items()}
        rec['test'] = [d, find_at(f, TX, TY)]
        out.append(rec)
    json.dump(out, open(os.path.join(HERE, 'data', 'ifb_pred.json'), 'w'), indent=0)
    print(len(out), 'configurations; e.g.', out[:2])
