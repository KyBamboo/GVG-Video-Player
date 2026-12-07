# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Data for fitting WMV 8's 8x4 and 4x8 inverse transforms: one inter macroblock (vector 0) on the known reference,
all six blocks coded, both halves of each (half code 10), random coefficients from chroma intra table 0 in the
measured scans (abt_scan.py), random quantisers; each half's dequantised coefficients (in place), the reference
under it, and Windows' output.

  python abt_data.py      writes data/abt_blocks.npz (not kept)
"""
import json, os, random
import numpy as np
import w8lib as L, w7model as M
import abt_probe as A

SC = json.load(open(os.path.join(L.DATA, 'scans.json')))
SCANS = {'110': [tuple(p) for p in SC['abt84']], '111': [tuple(p) for p in SC['abt48']]}
SHAPE = {'110': (4, 8), '111': (8, 4)}
CODES, ESC = M.ac_table('intra_chroma0')
MORE = [c for c in CODES if c[1] == 0]
LAST = [c for c in CODES if c[1] == 1]


def half(rng, q, scan, max_codes):
    bits, lv = '', {}
    pos = -1
    n = rng.randrange(max_codes)
    for i in range(n + 1):
        pool = LAST if i == n else MORE
        choices = [c for c in pool if pos + c[2] + 1 <= 31]
        if not choices:
            return None
        code, last, run, level = rng.choice(choices)
        s = rng.randrange(2)
        bits += code + str(s)
        pos += run + 1
        lv[scan[pos]] = -level if s else level
        if last:
            break
    if not lv or i != n:
        return None
    return bits, lv


def main(n=60, seed=1):
    rng = random.Random(seed)
    out = {k: dict(c=[], r=[], o=[], q=[]) for k in SCANS}
    planes = A.ref.planes
    regions = [(0, 16, 16), (0, 16, 24), (0, 24, 16), (0, 24, 24), (1, 8, 8), (2, 8, 8)]  # plane, y, x of each block
    for abt, scan in SCANS.items():
        rows, cols = SHAPE[abt]
        for t in range(n):
            q = rng.randrange(2, 24)
            A.Q = q
            A.CODE = A.P.TABLES[A.P.table_for(q, 0)][(0, 0b111111)]
            bits, halves = '', []
            for b in range(6):
                bb = '10'
                for h in range(2):
                    r = None
                    while r is None:
                        r = half(rng, q, scan, rng.randrange(1, 10))
                    bb += r[0]
                    halves.append((b, h, r[1]))
                bits += bb
            f = A.frame(abt, bits)
            if f is None:
                print('no picture (q %d)' % q)
                continue
            for b, h, lv in halves:
                pl, y, x = regions[b]
                y0, x0 = (y + 4 * h, x) if abt == '110' else (y, x + 4 * h)
                c = np.zeros((rows, cols), np.int64)
                for (v, u), l in lv.items():
                    c[v, u] = M.dequant_ac(l, q)
                out[abt]['c'].append(c)
                out[abt]['r'].append(planes[pl][y0:y0 + rows, x0:x0 + cols].astype(int))
                out[abt]['o'].append(f[pl][y0:y0 + rows, x0:x0 + cols].astype(int))
                out[abt]['q'].append(q)
    np.savez(os.path.join(L.DATA, 'abt_blocks.npz'), **{'%s_%s' % (k, f): np.array(v[f]) for k, v in out.items() for f in v})
    print({k: len(v['c']) for k, v in out.items()}, 'halves')


if __name__ == '__main__':
    main()
