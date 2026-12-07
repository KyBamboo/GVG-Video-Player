# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 loop filter: fits on data/x8_loop_v_qQ.npz (x8_loop3.py). Which pixels across the edge decide the
outcome, and candidate formulas checked sample by sample.

  python x8_loop_fit.py Q [explore|test NAME]
"""
import sys, os
import numpy as np
import w8lib as L

q = int(sys.argv[1])
z = np.load(os.path.join(L.DATA, 'x8_loop_v_q%d.npz' % q))
B, A = z['before'].astype(int), z['after'].astype(int)
mode = sys.argv[2] if len(sys.argv) > 2 else 'explore'

if mode == 'explore':
    for lo, hi in ((2, 6), (1, 7), (0, 8)):
        g = {}
        for b, a in zip(B, A):
            g.setdefault(tuple(b[lo:hi]), set()).add(tuple(a[2:6] - b[2:6]))
        incons = sum(1 for v in g.values() if len(v) > 1)
        print('pixels %d..%d: %d groups, %d inconsistent' % (lo, hi - 1, len(g), incons))
    np.set_printoptions(linewidth=200)
    idx = np.where((A != B).any(axis=1))[0][:40]
    for i in idx:
        b = B[i]
        print(b, (A[i] - b)[2:6], 'd=%d' % (b[2] - 4 * b[3] + 4 * b[4] - b[5]), 'step', b[4] - b[3])
