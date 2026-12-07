# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Vector prediction in interlaced frame P pictures, measured: hand-built pictures over a textured reference whose
macroblocks above and left of the one under test are random kinds (skipped, one vector, two field vectors, intra, four
vectors), no coefficients; every macroblock's vectors are read back from Windows' output (frame vectors, or each
field's by the 'split' rule of ifp_fieldmv.py), the one under test predicted only (two field vectors with none coded,
or four with none). Each configuration is saved for fitting rules (data/ifp_pred.json).

  python ifp_pred.py N [--kind 2mv|1mv|4mv|4mvf] [--seed S]
"""
import json, os, sys
import numpy as np
from numpy.lib.stride_tricks import sliding_window_view as win
import ifp as F, ifp_mode2 as M, ilab as I

SEED = 101
HERE = os.path.dirname(os.path.abspath(__file__))
MODES0 = {v: k for k, v in json.load(open(os.path.join(HERE, 'data', 'imbmode_codes.json')))['10'].items()}
BP = json.load(open(os.path.join(HERE, 'data', 'ibp_codes.json')))
BP2 = {v: k for k, v in BP['2mv0'].items()}
BP4 = {v: k for k, v in BP['4mv0'].items()}
_cache = {}

def planes(par):
    if par not in _cache:
        _cache[par] = F._phases_of(F.setup(SEED)[2][0][par::2], 0)
    return _cache[par]

def field_mvs(f, x0, y0, b, w=16, reach=24):
    """The luma vectors whose field prediction ('split') of field b of the w-wide block at (x0, y0) is the output."""
    lines = f[0][y0 + b:y0 + 16:2, x0:x0 + w].astype(np.int64)
    out = []
    for par in (0, 1):
        for (fx, fy), ph in planes(par).items():
            fl0 = (y0 + b) // 2 - reach
            a = ph[fl0 + 40:fl0 + 40 + 2 * reach + 8, x0 + 40 - reach:x0 + 40 + reach + w]
            hit = (win(a, (8, w)) == lines).all(axis=(2, 3))
            for j, i in zip(*np.nonzero(hit)):
                L = fl0 + j
                out.append((int((i - reach) * 4 + fx), int(4 * ((2 * L + par) - y0 - b) + fy)))
    return sorted(set(out))

def frame_mvs(f, x0, y0, w=16, reach=24):
    out = []
    blk = f[0][y0:y0 + w, x0:x0 + w].astype(np.int64)
    for (fx, fy), ph in F.phases(SEED, 0).items():
        a = ph[y0 + 40 - reach:y0 + 40 + reach + w, x0 + 40 - reach:x0 + 40 + reach + w]
        hit = (win(a, (w, w)) == blk).all(axis=(2, 3))
        for j, i in zip(*np.nonzero(hit)):
            out.append((int((i - reach) * 4 + fx), int((j - reach) * 4 + fy)))
    return sorted(set(out))

def rmv(rng, big=10):
    while True:
        v = (int(rng.integers(-big, big + 1)), int(rng.integers(-big, big + 1)))
        if v != (0, 0):
            return v

def mb_bits(kind, rng):
    if kind == '1mv':
        return MODES0['1mv'] + M.mvb(rmv(rng))
    if kind == '2mv':
        return MODES0['2mv'] + BP2[3] + M.mvb(rmv(rng)) + M.mvb(rmv(rng))
    if kind == '4mv':
        return MODES0['4mv'] + BP4[15] + ''.join(M.mvb(rmv(rng, 6)) for _ in range(4))
    if kind == '4mvf':
        return MODES0['4mvf'] + BP4[15] + ''.join(M.mvb(rmv(rng, 6)) for _ in range(4))
    if kind == 'intra':
        return MODES0['intra'] + '000' + I.ZL * 4 + I.ZC * 2
    return None

def measure(f, kind, mx, my):
    x0, y0 = mx * 16, my * 16
    if kind in ('skip', '1mv'):
        return {'frame': frame_mvs(f, x0, y0)}
    if kind == '2mv':
        return {'top': field_mvs(f, x0, y0, 0), 'bottom': field_mvs(f, x0, y0, 1)}
    if kind == '4mv':
        return {'b%d' % n: frame_mvs(f, x0 + (n & 1) * 8, y0 + (n >> 1) * 8, 8) for n in range(4)}
    if kind == '4mvf':
        return {'f%d' % n: field_mvs(f, x0 + (n & 1) * 8, y0, n >> 1, 8) for n in range(4)}
    return {}

TX, TY = 2, 2

def config(rng, test_kind, kinds):
    """A picture: the MBs above (left, over, right) and left of the test MB at (TX, TY) random kinds; all others skipped."""
    lay = {(x, TY - 1): kinds[int(rng.integers(len(kinds)))] for x in (TX - 1, TX, TX + 1) if x < F.MBW}
    lay[(TX - 1, TY)] = kinds[int(rng.integers(len(kinds)))]
    s = F.p_header(four=1, mbmodetab=0)
    bits = {}
    for my in range(F.MBH):
        for mx in range(F.MBW):
            if (mx, my) == (TX, TY):
                if test_kind == '2mv':
                    b = MODES0['2mv'] + BP2[0]
                elif test_kind == '4mv':
                    b = MODES0['4mv'] + BP4[0]
                elif test_kind == '4mvf':
                    b = MODES0['4mvf'] + BP4[0]
                else:
                    b = MODES0['1mv0+cbp frame'] + {v: k for k, v in json.load(open(os.path.join(HERE, 'data', 'icbp_codes.json')))['0'].items()}[1] + M.DC3
                s += '0' + b
            elif lay.get((mx, my), 'skip') != 'skip':
                b = mb_bits(lay[(mx, my)], rng)
                s += '0' + b
            else:
                s += '1'
    p, ref_u, ref = F.setup(SEED)
    fr, fails = I.decode(p, [ref_u, I.unit(s)], F.W_, F.H_)
    return lay, (fr[1] if len(fr) > 1 else None)

if __name__ == '__main__':
    a = sys.argv[1:]
    n = int(a[0])
    tk = a[a.index('--kind') + 1] if '--kind' in a else '2mv'
    rng = np.random.default_rng(int(a[a.index('--seed') + 1]) if '--seed' in a else 1)
    if '--at' in a:
        TX, TY = map(int, a[a.index('--at') + 1].split(','))
    kinds = ['skip', '1mv', '2mv', 'intra', '4mv', '4mvf']
    out = []
    path = os.path.join(HERE, 'data', 'ifp_pred_%s%s.json' % (tk, '' if (TX, TY) == (2, 2) else '_%d%d' % (TX, TY)))
    for k in range(n):
        lay, f = config(rng, tk, kinds)
        if F.broken(f):
            print('broken', lay)
            continue
        rec = {'%d,%d' % xy: [kd, measure(f, kd, *xy)] for xy, kd in lay.items()}
        rec['test'] = [tk, measure(f, tk, TX, TY)]
        out.append(rec)
        print(k, rec, flush=True)
    json.dump(out, open(path, 'w'), indent=0)
