# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 loop filter, one edge (x8_loop3.py samples, x8_loop_fit-style search in scratch): with p the 10
pixels v0..v9 across the edge (v4 | v5), a flatness count as MPEG-4 Annex F's (|v_i - v_i+1| <= (q + 10) >> 3
over the nine pairs: 2 to q 13, as Annex F's, then 3, 4, 5 from q 14, 22, 30) chooses: 6 or more and max - min of v1..v8 below 2q: the flat mode, v3..v6 each (3 v + the line from v2 to
v7 at its place * 5 + 4) >> 3; otherwise MPEG-4's default mode (WMV 8's own loop filter, v4 and v5).

  edge(p, q) -> new p (numpy rows: 10 x n)
  python x8lf.py Q [FLATRANGE]   checks data/x8_loop_v_qQ.npz
"""
import sys, os
import numpy as np
import w8model as WM


def edge(p, q, mode_flat_big='normal'):
    p = np.asarray(p).astype(np.int64)
    out = p.copy()
    cnt = (np.abs(np.diff(p, axis=0)) <= (q + 10) >> 3).sum(axis=0)     # 2 to q 13, 3 from 14, 4 from 22, 5 from 30
    v = p[1:9]
    rg = v.max(axis=0) - v.min(axis=0)
    n4, n5 = WM.filter_edge(v, q)
    flat = cnt >= 6
    fl = flat & (rg < 2 * q)
    nm = ~flat if mode_flat_big == 'none' else ~fl
    out[4] = np.where(nm, n4, out[4])
    out[5] = np.where(nm, n5, out[5])
    for k in range(3, 7):            # v3..v6 (rows 3..6)
        f = (3 * p[k] + (7 - k) * p[2] + (k - 2) * p[7] + 4) >> 3
        out[k] = np.where(fl, f, out[k])
    return out


if __name__ == '__main__':
    import w8lib as L
    q = int(sys.argv[1])
    z = np.load(os.path.join(L.DATA, 'x8_loop_v_q%d.npz' % q))
    B, A = z['before'].astype(np.int64), z['after'].astype(np.int64)
    for mfb in ('normal', 'none'):
        out = edge(B[:, 1:11].T, q, mfb).T
        ok = (out == A[:, 1:11]).all(axis=1)
        print('q %d, flat with range >= 2q -> %s: %d of %d exact' % (q, mfb, ok.sum(), len(ok)))
    p = B[:, 1:11].T
    cnt = (np.abs(np.diff(p, axis=0)) <= 2).sum(axis=0)
    rg = p[1:9].max(axis=0) - p[1:9].min(axis=0)
    s = (cnt >= 6) & (rg >= 2 * q)
    print('flat count but range >= 2q: %d samples, %d changed' % (s.sum(), (A[s] != B[s]).any(axis=1).sum()))
