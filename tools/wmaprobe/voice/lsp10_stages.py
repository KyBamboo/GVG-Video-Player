# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""lsp10i final: stages 1-3 on bases 88 and 29, 4 shifts x 6 reps each."""
import vdata
import json
import numpy as np
import vlib as V
import vlsp

t = V.vtypes()[0]
sizes = [256, 64, 32, 32]
out = {}
for b0 in (88, 29):
    for s in (1, 2, 3):
        sets = []
        for v in range(sizes[s]):
            L = [b0, 0, 0, 0]; L[s] = v; sets.append(tuple(L))
        w, res = vlsp.measure(t, sets, shifts=(0, 7, 13, 21))
        out['b%d_s%d' % (b0, s)] = w.tolist()
        print('base %d stage %d: worst normalized residual %.2f, min gap %.4f' % (b0, s, res.max(), vlsp.gaps(w).min()))
json.dump(out, open(vdata.path('lsp10i_s123_final.json'), 'w'))
for s in (1, 2, 3):
    A = np.array(out['b88_s%d' % s]); B = np.array(out['b29_s%d' % s])
    print('stage %d: base consistency rms %.2e max %.2e' % (s, np.sqrt((((A - A[0]) - (B - B[0])) ** 2).mean()), np.abs((A - A[0]) - (B - B[0])).max()))
