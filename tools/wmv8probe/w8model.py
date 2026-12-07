# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""What WMV 8 adds to the WMV 7 model (w7model, w7frame, w7pframe), as measured. So far: the loop filter.

The loop filter (lf_probe.py, lf_sweep.py, data/lf_sweep.json): at each 8x8 block edge, with v1..v8 the four pixels
each side (v4 | v5 the edge), as MPEG-4 Part 2's deblocking filter (Annex F) in its default mode:
  a0 = (2 v3 - 5 v4 + 5 v5 - 2 v6 + 4) >> 3, a1 and a2 the same inside each block (v1..v4, v5..v8);
  if |a0| < q: a0' = sign(a0) min(|a0|, |a1|, |a2|), d = 5 (a0' - a0) / 8 (truncated), clipped between 0 and
  (v4 - v5) / 2; v4 -= d, v5 += d.
`order` says which edges go first: 'h' the horizontal ones (filtering down columns), 'v' the vertical ones."""
import numpy as np
import idct_fit as F


def H4(a, b, c, d):
    """WMV 8's half-pixel filter (mspel_fit.py): (-a + 9 b + 9 c - d + 8) >> 4, clamped."""
    return np.clip((-a + 9 * b + 9 * c - d + 8) >> 4, 0, 255)


def mc_mspel(plane, mx, my, x0, y0, size, hshift, r16=8, r2=1):
    """A size x size luma block displaced by (mx, my) half pixels under the sub-pixel switch (mspel_fit2.py):
    whole pixels copied; half in x: H on the row; half in y: V on the column; both: V of H rows; with hshift a
    quarter pixel further right, the average (+1) with the value half a pixel to the right (the next pixel, the
    both-halves value, the next column's V). Edges extended."""
    P = plane.astype(np.int64)
    ys = np.clip(np.arange(y0 + (my >> 1) - 1, y0 + (my >> 1) + size + 3), 0, P.shape[0] - 1)
    xs = np.clip(np.arange(x0 + (mx >> 1) - 1, x0 + (mx >> 1) + size + 3), 0, P.shape[1] - 1)
    w = P[np.ix_(ys, xs)]  # rows -1..size+1, columns -1..size+2 around the whole-pixel position
    hx, hy = mx & 1, my & 1
    pix = lambda dy, dx: w[1 + dy:1 + dy + size, 1 + dx:1 + dx + size]
    hrows = lambda dy: H4(pix(dy, -1), pix(dy, 0), pix(dy, 1), pix(dy, 2))  # H at x + 1/2, row dy
    vcol = lambda dx: H4(pix(-1, dx), pix(0, dx), pix(1, dx), pix(2, dx))
    if not hx and not hy:
        return pix(0, 0)
    if hx and not hy:
        h = hrows(0)
        return (h + pix(0, 1) + r2) >> 1 if hshift else h
    hv = H4(hrows(-1), hrows(0), hrows(1), hrows(2))
    if hy and not hx:
        v = vcol(0)
        return (v + hv + r2) >> 1 if hshift else v
    return (hv + vcol(1) + r2) >> 1 if hshift else hv


W4, W2, W6 = 2896, 3784, 1568


def _p4(x, rnd, shift):
    x0, x1, x2, x3 = (int(v) for v in x)
    a0, a1 = W4 * (x0 + x2), W4 * (x0 - x2)
    b0, b1 = W2 * x1 + W6 * x3, W6 * x1 - W2 * x3
    return [(a0 + b0 + rnd) >> shift, (a1 + b1 + rnd) >> shift, (a1 - b1 + rnd) >> shift, (a0 - b0 + rnd) >> shift]


def idct84(c):
    """WMV 8's 8-wide, 4-high inverse transform (abt_fit5.py): MPEG-2's reference row pass on each row, then the
    4-point pass down each column, (sum + 2^16) >> 17."""
    R = np.array([F.mpeg2_ref_1d_row([int(v) for v in row]) for row in c])
    return np.array([_p4(R[:, x], 1 << 16, 17) for x in range(8)]).T


def idct48(c):
    """WMV 8's 4-wide, 8-high inverse transform: the 4-point pass along each row, (sum + 128) >> 8, then MPEG-2's
    reference column pass down each column."""
    R = np.array([_p4(row, 128, 8) for row in c])
    return np.array([F.mpeg2_ref_1d_col([int(v) for v in R[:, x]]) for x in range(4)]).T


HALF_CODE = {(1, 0): '11', (0, 1): '0', (1, 1): '10'}  # (first half coded, second half coded) -> code (abt_probe.py)


def _tdiv(a, b):
    """C division (truncating towards zero), elementwise."""
    return np.where(a >= 0, a // b, -((-a) // b))


def filter_edge(v, q):
    """v: 8 x n array (the 8 pixels across an edge, for n positions along it); returns the new v4 and v5 rows."""
    v = v.astype(np.int64)
    v1, v2, v3, v4, v5, v6, v7, v8 = v
    a0 = (2 * v3 - 5 * v4 + 5 * v5 - 2 * v6 + 4) >> 3
    a1 = (2 * v1 - 5 * v2 + 5 * v3 - 2 * v4 + 4) >> 3
    a2 = (2 * v5 - 5 * v6 + 5 * v7 - 2 * v8 + 4) >> 3
    a0p = np.sign(a0) * np.minimum(np.abs(a0), np.minimum(np.abs(a1), np.abs(a2)))
    d = _tdiv(5 * (a0p - a0), 8)
    lim = _tdiv(v4 - v5, 2)
    d = np.clip(d, np.minimum(0, lim), np.maximum(0, lim))
    d = np.where(np.abs(a0) < q, d, 0)
    return v4 - d, v5 + d


def loop_filter(plane, q, order='h', edges=None):
    """The filtered plane. edges(kind, k) -> boolean mask along the edge (None: every edge everywhere): kind 'h'
    for the horizontal edge above block row k, 'v' for the vertical one left of block column k."""
    p = plane.astype(np.int64).copy()
    h, w = p.shape
    for kind in (order, 'v' if order == 'h' else 'h'):
        if kind == 'h':
            for y in range(8, h, 8):
                if y + 4 > h:
                    continue
                n4, n5 = filter_edge(p[y - 4:y + 4, :], q)
                m = np.ones(w, bool) if edges is None else edges('h', y // 8)
                p[y - 1, m], p[y, m] = n4[m], n5[m]
        else:
            for x in range(8, w, 8):
                if x + 4 > w:
                    continue
                n4, n5 = filter_edge(p[:, x - 4:x + 4].T, q)
                m = np.ones(h, bool) if edges is None else edges('v', x // 8)
                p[m, x - 1], p[m, x] = n4[m], n5[m]
    return np.clip(p, 0, 255)
