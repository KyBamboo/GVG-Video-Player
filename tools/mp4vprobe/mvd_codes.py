# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The motion vector difference code table, walked (f_code 1: half-pel units, no residual bits).

Macroblock 0 of a P frame (its prediction is 0: no neighbours) is coded inter with no coefficients and the
candidate as its horizontal difference (vertical: '1', thought to be 0); the rest are skipped. A candidate is a
code if the frame decodes with macroblock 0 the reference moved by some half-pel amount (edges repeated) and
everything else the reference. Chroma is checked against mc.chroma_mv."""
import itertools, json, os, sys
import numpy as np
from mp4vlib import Vol
import pfr, mc

W, H = 96, 64
v = Vol(W, H)
rng = np.random.default_rng(7)
t = pfr.tiles(rng, W, H)
ref = pfr.reference_picture(t)


def moved(s, axis, other):
    """Macroblock 0's move (half-pels along axis) with s on that axis and `other` (a code) on the other; None."""
    def write(p):
        p.put(0, 1)
        p.code('1')  # inter, cbpc 0
        p.code('11')  # cbpy: none (inter)
        p.code(s if axis == 0 else other)
        p.code(other if axis == 0 else s)
        for _ in range((W // 16) * (H // 16) - 1):
            p.put(1, 1)
    out = pfr.run(v, t, write)
    if out is None:
        return None
    rest = out[0].copy()
    rest[:16, :16] = ref[0][:16, :16]
    if not (rest == ref[0]).all():
        return None
    o = {'1': 0, '010': 1}[other]
    for d in range(-64, 65):
        mvx, mvy = (d, o) if axis == 0 else (o, d)
        if (mc.predict(ref[0], 0, 0, 16, 16, mvx, mvy) == out[0][:16, :16]).all():
            cx, cy = mc.chroma_mv(mvx), mc.chroma_mv(mvy)
            chroma_ok = all((mc.predict(ref[i], 0, 0, 8, 8, cx, cy) == out[i][:8, :8]).all() for i in (1, 2))
            return d, chroma_ok
    return None


def try_code(s, axis):
    a, b = moved(s, axis, '1'), moved(s, axis, '010')
    if a and b and a[0] == b[0]:
        return a[0], a[1] and b[1]
    return None


found = {}
for n in range(1, 14):
    for bits in itertools.product('01', repeat=n):
        s = ''.join(bits)
        if any(s.startswith(k) for k in found):
            continue
        r = try_code(s, 0)
        if r:
            found[s] = r
kraft = sum(2.0 ** -len(c) for c in found)
vals = sorted(r[0] for r in found.values())
print('%d codes, Kraft %.6f, values %d..%d, all distinct %s, chroma as hypothesised for all: %s' %
      (len(found), kraft, vals[0], vals[-1], len(set(vals)) == len(vals), all(r[1] for r in found.values())))
for s, (d, c) in sorted(found.items(), key=lambda x: x[1][0]):
    print('  %+3d  %s%s' % (d, s, '' if c else '  (chroma differs)'))
# the vertical difference with the same codes
bad = [s for s, (d, c) in found.items() if not (try_code(s, 1) or (None,))[0] == d]
print('vertical: %d of %d codes mean the same' % (len(found) - len(bad), len(found)))
json.dump({s: d for s, (d, c) in found.items()}, open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'data', 'mvd.json'), 'w'), indent=0)
