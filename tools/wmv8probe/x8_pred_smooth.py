# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Block 5's smooth prediction (code 0 in x8_pred5.py's context) tested as a hypothesis read off its fitted weights
(they fall by about 1/sqrt 2 per pixel of distance): sums along the left column and the top row (with the top-right
block's first pixels for the right-hand columns), weight 2^-(d/2) for distance d done as shifts with 181/256 for the
odd half; then each pixel (top sum of its column x A + left sum of its row x B + 2^15) >> 16 with integers A, B per
pixel, searched so that every context comes out exact."""
import sys, os, json
import numpy as np
import x8w as W

Z = np.load(os.path.join(W.L.DATA, 'x8_pred5.npz'))
CT, PR = Z['ctx'].astype(int), Z['pred'].astype(int)
TOP_EXTRA = {8: range(5, 8), 9: range(5, 8), 10: range(7, 8), 11: range(7, 8)}


def sums(vals, extra=None):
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


TS = np.array([sums(c[7, 8:24], TOP_EXTRA) for c in CT])
LS = np.array([sums(c[8:16, 7]) for c in CT])
table = {}
bad = []
for y in range(8):
    for x in range(8):
        v = PR[:, 0, y, x]
        a = np.vstack([TS[:, x], LS[:, y]]).T.astype(float)
        w, *_ = np.linalg.lstsq(a, v * 65536.0, rcond=None)
        best = None
        for dA in range(-60, 61):
            A = int(round(w[0])) + dA
            # for this A the range of B allowed by every context
            lo = (v * 65536 - 32768 - TS[:, x] * A) / LS[:, y]
            hi = ((v + 1) * 65536 - 32768 - TS[:, x] * A) / LS[:, y]
            bl, bh = int(np.ceil(lo.max())), int(np.ceil(hi.min())) - 1
            if bl <= bh:
                best = (A, bl, bh)
                break
        table[(y, x)] = best
        if best is None:
            bad.append((y, x))
print('pixels with no integer pair: %d %s' % (len(bad), bad[:10]))
for y in range(8):
    print(' '.join('%s' % (('%d,%d' % table[(y, x)][:2]) if table[(y, x)] else '-') for x in range(8)))
json.dump({'%d%d' % k: v for k, v in table.items()}, open(os.path.join(W.L.DATA, 'x8_smooth_weights.json'), 'w'))
