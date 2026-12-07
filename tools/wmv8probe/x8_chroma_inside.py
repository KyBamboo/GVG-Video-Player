# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: which prediction a chroma block inside the frame (row and column >= 1) uses. Random frames (x8model);
for each first differing inner chroma block the frame is decoded again with each of the 12 predictions there, and
the ones that make the block Windows' are printed with features: its edge range, the chroma DC step, the
neighbouring chroma blocks' predictions and the luma classes around."""
import sys, random
import numpy as np
import x8lab as X
import x8model as M
import x8_fuzz as FZ

M.HYP['dc_tables'] = [0, 2, 3]
w, h, q, n = int(sys.argv[1]), int(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4])
rng = random.Random(int(sys.argv[5]) if len(sys.argv) > 5 else 8)
CH = {}
orig = M.X8Model.chroma


def chroma(self, plane, cy, cx):
    orig(self, plane, cy, cx)


for i in range(n):
    M.HYP['chroma_inside'] = lambda m, e, cy, cx: 0
    m = M.X8Model(w, h, q, rng=rng)
    try:
        m.run()
    except M.Unknown:
        continue
    f = X.frame(m.bits, q, w, h)
    if f is None:
        continue
    d = FZ.first_diff(m, f, w, h)
    if not d or d[0] not in 'UV':
        continue
    pl = 1 if d[0] == 'U' else 2
    cy, cx = map(int, d[2:-1].split(','))
    if not (cy and cx):
        continue
    good = []
    for k in range(12):
        M.HYP['chroma_inside'] = (lambda kk: (lambda mm, e, yy, xx: kk if (yy, xx) == (cy, cx) else 0))(k)
        md = M.X8Model(w, h, q, bits=m.bits)
        try:
            md.run()
        except Exception:
            continue
        P = md.U if pl == 1 else md.V
        if np.array_equal(P[cy * 8:cy * 8 + 8, cx * 8:cx * 8 + 8], f[pl][cy * 8:cy * 8 + 8, cx * 8:cx * 8 + 8]):
            good.append(k)
    P = m.U if pl == 1 else m.V
    e = m.edges(P, cy, cx, m.bw // 2)
    rg = int(np.ptp(np.concatenate([e['L'], e['T'][:8]])))
    lc = {(yy, xx): m.pclass.get((yy, xx)) for yy in (2 * cy - 1, 2 * cy, 2 * cy + 1) for xx in (2 * cx - 1, 2 * cx, 2 * cx + 1)}
    print('%s: works %s; range %d (step %d); luma classes around %s' % (d, good, rg, q + ((q + 3) >> 3),
          ' '.join('%d%d:%s' % (k[0], k[1], v) for k, v in sorted(lc.items()))), flush=True)
