# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Quarter-pel motion compensation, measured.

Hypotheses (variants chosen by keyword):
- The block's (n+1) x (n+1) reference area at the vector's whole part (edges of the picture repeated).
- Half samples by the 8-tap filter (-1, 3, -6, 20, 20, -6, 3, -1) / 32, (sum + 16 - rounding) >> 5, clipped; taps
  past the area mirrored inside it (s[-k] = s[k-1], s[n+k] = s[n+1-k]); the centre half sample filtered
  horizontally (all n+1 rows) then vertically.
- Quarter samples from the 2x grid of full and half samples by averaging; which ones for the diagonals is
  what this measures."""
import numpy as np
import mc

TAPS = np.array([-1, 3, -6, 20, 20, -6, 3, -1])


def area(plane, x, y, n):
    h, w = plane.shape
    ys = np.clip(np.arange(y, y + n + 1), 0, h - 1)
    xs = np.clip(np.arange(x, x + n + 1), 0, w - 1)
    return plane[ys][:, xs].astype(int)


def filt(rows, rnd, mirror='sym'):
    """Half samples between the n+1 samples of each row (n of them), 8 taps, mirrored ends."""
    n1 = rows.shape[1]
    out = np.zeros((rows.shape[0], n1 - 1), int)
    for i in range(n1 - 1):
        acc = 0
        for k, c in enumerate(TAPS):
            j = i - 3 + k
            if j < 0:
                j = -j - 1 if mirror == 'sym' else 0
            elif j > n1 - 1:
                j = 2 * (n1 - 1) - j + 1 if mirror == 'sym' else n1 - 1
            acc = acc + c * rows[:, j]
        out[:, i] = np.clip((acc + 16 - rnd) >> 5, 0, 255)
    return out


def grids(plane, x, y, n, rnd):
    """full (n+1)^2, h (n+1 x n), v (n x n+1), hv (n x n)."""
    a = area(plane, x, y, n)
    h = filt(a, rnd)
    v = filt(a.T, rnd).T
    hv = filt(h.T, rnd).T
    return a, h, v, hv


def avg(a, b, rnd):
    return (a + b + 1 - rnd) >> 1


def predict_sep(plane, x0, y0, n, mvx, mvy, rnd=0):
    """Horizontally first, to the quarter position (filter, then average), over all n+1 rows; then vertically on
    those values the same way."""
    ix, fx = x0 + (mvx >> 2), mvx & 3
    iy, fy = y0 + (mvy >> 2), mvy & 3
    a = area(plane, ix, iy, n)
    h = filt(a, rnd)
    R = {0: a[:, :n], 2: h, 1: avg(a[:, :n], h, rnd), 3: avg(h, a[:, 1:], rnd)}[fx]  # n+1 rows, n columns
    v = filt(R.T, rnd).T  # n rows
    return {0: R[:n], 2: v, 1: avg(R[:n], v, rnd), 3: avg(v, R[1:], rnd)}[fy]


def predict_rect(plane, x0, y0, nw, nh, mvx, mvy, rnd=0):
    """predict_sep for an nw x nh block: the (nw+1) x (nh+1) area, taps mirrored inside it."""
    ix, fx = x0 + (mvx >> 2), mvx & 3
    iy, fy = y0 + (mvy >> 2), mvy & 3
    h_, w_ = plane.shape
    ys = np.clip(np.arange(iy, iy + nh + 1), 0, h_ - 1)
    xs = np.clip(np.arange(ix, ix + nw + 1), 0, w_ - 1)
    a = plane[ys][:, xs].astype(int)
    hh = filt(a, rnd)
    R = {0: a[:, :nw], 2: hh, 1: avg(a[:, :nw], hh, rnd), 3: avg(hh, a[:, 1:], rnd)}[fx]  # nh+1 rows, nw columns
    v = filt(R.T, rnd).T  # nh rows
    return {0: R[:nh], 2: v, 1: avg(R[:nh], v, rnd), 3: avg(v, R[1:], rnd)}[fy]


PAD = 32


def predict_field(plane, x0, fy0, nw, nh, mvx, mvy, sel, rnd=0):
    """A field block in quarter samples of the field: field `sel` of the reference padded as a frame."""
    padded = np.pad(plane, PAD, mode='edge')
    field = padded[sel::2]  # (PAD even) field row f at f + PAD / 2
    return predict_rect(field, x0 + PAD, fy0 + PAD // 2, nw, nh, mvx, mvy, rnd)


def predict(plane, x0, y0, n, mvx, mvy, rnd=0, diag='sep'):
    if diag == 'sep':
        return predict_sep(plane, x0, y0, n, mvx, mvy, rnd)
    ix, fx = x0 + (mvx >> 2), mvx & 3
    iy, fy = y0 + (mvy >> 2), mvy & 3
    a, h, v, hv = grids(plane, ix, iy, n, rnd)
    F = lambda dx, dy: a[dy:dy + n, dx:dx + n]
    H = lambda dy: h[dy:dy + n, :]
    V = lambda dx: v[:, dx:dx + n]
    C = hv
    tbl = {
        (0, 0): lambda: F(0, 0), (2, 0): lambda: H(0), (0, 2): lambda: V(0), (2, 2): lambda: C,
        (1, 0): lambda: avg(F(0, 0), H(0), rnd), (3, 0): lambda: avg(H(0), F(1, 0), rnd),
        (0, 1): lambda: avg(F(0, 0), V(0), rnd), (0, 3): lambda: avg(V(0), F(0, 1), rnd),
        (2, 1): lambda: avg(H(0), C, rnd), (2, 3): lambda: avg(C, H(1), rnd),
        (1, 2): lambda: avg(V(0), C, rnd), (3, 2): lambda: avg(C, V(1), rnd),
    }
    if (fx, fy) in tbl:
        return tbl[(fx, fy)]()
    # the diagonal quarter positions
    hx = H(0 if fy == 1 else 1)  # the horizontal half sample in the row above / below
    vx = V(0 if fx == 1 else 1)
    fl = F(0 if fx == 1 else 1, 0 if fy == 1 else 1)
    if diag == 'h_v':
        return avg(hx, vx, rnd)
    if diag == 'hv_full':
        return avg(C, fl, rnd)
    if diag == 'l4':
        return (fl + hx + vx + C + 2 - rnd) >> 2
    raise ValueError(diag)
