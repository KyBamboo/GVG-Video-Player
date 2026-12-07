# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""One random P-frame sequence from w7pframe.check, in detail: the macroblock kinds of the first picture that
differs, and for each block that differs, Windows minus the model (uniform: the DC level is off by that much).

  python p_debug.py SEED SEQUENCE [key=value ...]   (the same options as the check that failed)
"""
import sys
import numpy as np
import w7pframe as P
import w7model as M

seed, t = int(sys.argv[1]), int(sys.argv[2])
kw = dict(frames=2, kbit=40, odds=(0.2, 0.5, 0.3), inter_intra=True)
for a in sys.argv[3:]:
    k, v = a.split('=')
    kw[k] = eval(v)
fr, want, models = P.check(t + 1, seed, only=t, verbose=0, **kw)
for j in range(1, len(want)):
    f, w, m = fr[j], want[j], models[j]
    if all((f[i].astype(int) == w[i]).all() for i in range(3)):
        continue
    print('picture %d: q %d, scale %d' % (j, m.q, M.dc_scale(m.q)))
    for y in range(m.mbh):
        print('  ' + ' | '.join('%-22s' % m.kinds[(x, y)] for x in range(m.mbw)))
    for pl in range(3):
        n = 8
        for by in range(w[pl].shape[0] // n):
            for bx in range(w[pl].shape[1] // n):
                d = f[pl][by * n:by * n + n, bx * n:bx * n + n].astype(int) - w[pl][by * n:by * n + n, bx * n:bx * n + n]
                if d.any():
                    mb = (bx // 2, by // 2) if pl == 0 else (bx, by)
                    lv = m.dc[pl].get((bx, by))
                    print('  plane %d block (%d,%d) of mb %s, model DC level %s: diff %s' % (
                        pl, bx, by, mb, lv, 'uniform %d' % d[0, 0] if (d == d[0, 0]).all() else
                        'min %d max %d mean %.2f' % (d.min(), d.max(), d.mean())))
    break
