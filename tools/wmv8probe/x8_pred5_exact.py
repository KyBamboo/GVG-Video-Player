# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Exact formulas for block 5's predictions (x8_pred5.py data, neighbours after code 0), tested on every context:
L = left column (frame column 7, rows 8-15), L6 the column before it, T = top row (frame row 7, columns 8-23,
the top-right block included), T6 the row above, C = the corner (7, 7)."""
import sys, os
import numpy as np
import x8w as W

if __name__ == '__main__':
    Z = np.load(os.path.join(W.L.DATA, sys.argv[1] if len(sys.argv) > 1 else 'x8_pred5.npz'))
    CT, PR = Z['ctx'], Z['pred']


def edges(c):
    return dict(L=c[8:16, 7], L6=c[8:16, 6], T=c[7, 8:24], T6=c[6, 8:24], C=c[7, 7])


def tl(e, d):
    """The edge along the top-left corner: d >= 0 the top row's d - 1 (-1 the corner), d < 0 the left column's -d - 1."""
    return e['C'] if d == 0 else (e['T'][d - 1] if d > 0 else e['L'][-d - 1])


F = {
    1: lambda e, y, x: (int(e['L'][y]) + e['L6'][y] + 1) >> 1,
    2: lambda e, y, x: (int(e['T'][x]) + e['T6'][x] + 1) >> 1,
    3: lambda e, y, x: ((8 - x) * int(e['L'][y]) + x * int(e['T'][x]) + 4) >> 3,
    4: lambda e, y, x: ((8 - y) * int(e['T'][x]) + y * int(e['L'][y]) + 4) >> 3,
    5: lambda e, y, x: tl(e, x - y),
    6: lambda e, y, x: e['T'][min(x + y + 1, 15)],
    7: lambda e, y, x: e['L'][min(x + y + 1, 7)],
    8: lambda e, y, x: e['T'][min(x + 2 * y + 2, 15)],
    9: lambda e, y, x: e['T'][min(x + ((y + 1) >> 1), 15)],
    10: lambda e, y, x: e['T'][x - ((y + 1) >> 1)] if x - ((y + 1) >> 1) >= 0 else (
        e['C'] if x - ((y + 1) >> 1) == -1 and (y - 2 * x - 2) < 0 else e['L'][y - 2 * x - 2]),
    11: lambda e, y, x: ((int(tl(e, x - 2 * y - 1)) + tl(e, x - 2 * y) + 1) >> 1) if x >= 2 * y + 1 else tl(e, -(y - 1 - (x >> 1)) - 1),
}
import json
_SW = {k: v for k, v in json.load(open(os.path.join(W.L.DATA, 'x8_smooth_weights.json'))).items()}
_EXTRA = {8: range(5, 8), 9: range(5, 8), 10: range(7, 8), 11: range(7, 8)}


def _sums(vals, extra=None):
    s = [[0] * 8, [0] * 8]
    for i, v in enumerate(vals[:8]):
        a = int(v) << 4
        for j in range(8):
            p = abs(i - j)
            s[p & 1][j] += a >> (p >> 1)
    for i, js in (extra or {}).items():
        a = int(vals[i]) << 4
        for j in js:
            p = abs(i - j)
            s[p & 1][j] += a >> (p >> 1)
    return [s[0][j] + ((s[1][j] * 181 + 128) >> 8) for j in range(8)]


def smooth(e):
    ts, ls = _sums(e['T'], _EXTRA), _sums(e['L'])
    return np.array([[(ts[x] * _SW['%d%d' % (y, x)][0] + ls[y] * _SW['%d%d' % (y, x)][1] + 32768) >> 16 for x in range(8)]
                     for y in range(8)])


_cache0 = {}
F[0] = lambda e, y, x: smooth(e)[y, x]

for k, fn in sorted(F.items()) if __name__ == '__main__' else []:
    bad = 0
    ex = None
    for i in range(len(CT)):
        e = edges(CT[i].astype(int))
        want = np.array([[fn(e, y, x) for x in range(8)] for y in range(8)])
        if not np.array_equal(want, PR[i, k]):
            bad += 1
            if ex is None:
                d = np.argwhere(want != PR[i, k])
                ex = (i, [tuple(p) for p in d[:4]])
    print('code %2d: %d of %d contexts differ %s' % (k, bad, len(CT), ex or ''))
