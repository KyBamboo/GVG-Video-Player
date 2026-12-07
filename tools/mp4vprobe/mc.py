# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Motion compensation as hypothesised, in Python (checked by the probes against Windows):
- half-pel luma: between two samples (a + b + 1 - rounding) >> 1, among four (a + b + c + d + 2 - rounding) >> 2;
- the reference extends past its edges by repeating the edge samples (unrestricted vectors);
- a 1-vector macroblock's chroma vector (half-pel chroma units) is the luma vector (half-pel luma units) halved,
  quarter positions going to the half: (m >> 1) | (m & 1)."""
import numpy as np


def sample(plane, ys, xs):
    h, w = plane.shape
    return plane[np.clip(ys, 0, h - 1)][:, np.clip(xs, 0, w - 1)]


def predict(plane, x0, y0, bw, bh, mvx, mvy, rounding=0):
    """A bw x bh block at (x0, y0) moved by (mvx, mvy) half-pels."""
    ix, fx = x0 + (mvx >> 1), mvx & 1
    iy, fy = y0 + (mvy >> 1), mvy & 1
    xs = np.arange(ix, ix + bw + 1)
    ys = np.arange(iy, iy + bh + 1)
    p = sample(plane, ys, xs).astype(int)
    a, b, c, d = p[:-1, :-1], p[:-1, 1:], p[1:, :-1], p[1:, 1:]
    if fx and fy:
        return (a + b + c + d + 2 - rounding) >> 2
    if fx:
        return (a + b + 1 - rounding) >> 1
    if fy:
        return (a + c + 1 - rounding) >> 1
    return a


FIELD_EDGE = 'frame'  # field rows past the edges: 'frame' (the frame's edge rows repeated, whichever field) or 'field'


def predict_field(plane, x0, fy0, bw, bh, mvx, mvy, sel, rounding=0):
    """A bw x bh block of field `sel` (0 top: the even rows) at field row fy0, moved by a field vector (half samples
    of the field). Field row r is frame row 2 r + sel, past the edges the frame's edge rows (FIELD_EDGE 'frame': the
    reference padded as a frame) or the field's own."""
    if FIELD_EDGE == 'field':
        return predict(plane[sel::2], x0, fy0, bw, bh, mvx, mvy, rounding)
    ix, fx = x0 + (mvx >> 1), mvx & 1
    iy, fy = fy0 + (mvy >> 1), mvy & 1
    h, w = plane.shape
    rows = np.clip(2 * np.arange(iy, iy + bh + 1) + sel, 0, h - 1)
    p = plane[rows][:, np.clip(np.arange(ix, ix + bw + 1), 0, w - 1)].astype(int)
    a, b, c, d = p[:-1, :-1], p[:-1, 1:], p[1:, :-1], p[1:, 1:]
    if fx and fy:
        return (a + b + c + d + 2 - rounding) >> 2
    if fx:
        return (a + b + 1 - rounding) >> 1
    if fy:
        return (a + c + 1 - rounding) >> 1
    return a


def chroma_mv(m):
    return (m >> 1) | (m & 1)
