# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The scans of WMV 8's 8x4 and 4x8 transform halves (abt_probe.py): block 0 (or a chroma block) of one inter
macroblock, one half coded with k run-0 level-1 codes that don't end it and one that does (chroma intra table 0,
which inter blocks use); each repeat one more coefficient, read from the residual by fitting the cosine basis of the
half's shape.

  python abt_scan.py      adds 'abt84' and 'abt48' (lists of (row, column) within the half) to data/scans.json
"""
import json, math, os
import numpy as np
import w8lib as L, w7model as M
import abt_probe as A

Q = 10
A.Q = Q
A.CODE = A.P.TABLES[A.P.table_for(Q, 0)][(0, 0b100000)]
QV = 2 * Q + ((Q - 1) | 1)
codes = M.ACJ['intra_chroma0']['codes']
MORE = min((c for c, e in codes.items() if e[0] == 0 and e[2] == 1 and e[1] == [1, 0]), key=len)
END = min((c for c, e in codes.items() if e[0] == 1 and e[2] == 1 and e[1] == [1, 0]), key=len)


def dct(n):
    return np.array([[(math.sqrt(1 / n) if u == 0 else math.sqrt(2 / n)) * math.cos((2 * x + 1) * u * math.pi / (2 * n))
                      for x in range(n)] for u in range(n)])


def measure(abt, sub_code, rows, cols, region):
    """region: (y0, x0) of the half inside block 0."""
    Ar, Ac = dct(rows), dct(cols)
    scan, prev = [], set()
    for n in range(0, 40):
        f = A.frame(abt, sub_code + (MORE + '0') * n + END + '0')
        d = A.residual(f)
        if d is None:
            print('  broken at %d repeats' % n)
            break
        y0, x0 = region
        h = d[y0:y0 + rows, x0:x0 + cols].astype(float)
        est = Ar @ h @ Ac.T
        pos = {(v, u) for v in range(rows) for u in range(cols) if abs(est[v, u]) > 0.5 * QV / math.sqrt(64 / (rows * cols)) / 2}
        new = pos - prev
        if len(new) != 1:
            print('  %d repeats: %d new %s' % (n, len(new), sorted(new)))
            break
        scan.append(new.pop())
        prev = pos
    return scan


if __name__ == '__main__':
    scans = json.load(open(os.path.join(L.DATA, 'scans.json')))
    s84 = measure('110', '11', 4, 8, (0, 0))   # top half
    print('8x4 (top half): %d positions: %s' % (len(s84), ' '.join('%d%d' % p for p in s84)))
    s84b = measure('110', '0', 4, 8, (4, 0))   # bottom half
    print('8x4 (bottom half) the same:', s84b == s84)
    s48 = measure('111', '11', 8, 4, (0, 0))   # left half
    print('4x8 (left half): %d positions: %s' % (len(s48), ' '.join('%d%d' % p for p in s48)))
    s48b = measure('111', '0', 8, 4, (0, 4))
    print('4x8 (right half) the same:', s48b == s48)
    if len(s84) == 32 and len(s48) == 32:
        scans['abt84'], scans['abt48'] = [list(p) for p in s84], [list(p) for p in s48]
        json.dump(scans, open(os.path.join(L.DATA, 'scans.json'), 'w'))
        print('saved')
