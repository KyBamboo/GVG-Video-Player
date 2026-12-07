# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The inverse transform as measured, in numpy: for reading coefficients back out of Windows' output."""
import numpy as np

T8 = np.array([[12, 12, 12, 12, 12, 12, 12, 12],
               [16, 15, 9, 4, -4, -9, -15, -16],
               [16, 6, -6, -16, -16, -6, 6, 16],
               [15, -4, -16, -9, 9, 16, 4, -15],
               [12, -12, -12, 12, 12, -12, -12, 12],
               [9, -16, 4, 15, -15, -4, 16, -9],
               [6, -16, 16, -6, -6, 16, -16, 6],
               [4, -9, 15, -16, 16, -15, 9, -4]], dtype=np.int64)

def idct8(coef):
    """8x8 inverse: coef[v, u] (v the vertical frequency). Rows first, >> 3 with 4 added; then columns, >> 7 with 64
    added, one more on the lower half."""
    a = (coef @ T8 + 4) >> 3            # each row: sum over u of coef[v, u] * T8[u, x]
    b = T8.T @ a                        # each column: sum over v of T8[v, y] * a[v, x]
    b = (b + 64 + np.array([[0], [0], [0], [0], [1], [1], [1], [1]])) >> 7
    return b

def single(v, u, value, dc):
    c = np.zeros((8, 8), dtype=np.int64)
    c[0, 0] = dc
    c[v, u] = value if (v or u) else dc + value
    return idct8(c)

def read_single(block, dc):
    """(v, u, value) if an 8x8 output block is exactly a DC of dc plus one coefficient (no clipping), else None."""
    b = block.astype(np.int64)
    if b.min() == b.max():
        return None
    for v in range(8):
        for u in range(8):
            if not (u or v):
                continue
            # the coefficient's size from the block's strongest difference
            base = idct8(np.array([[dc] + [0] * 7] + [[0] * 8] * 7))
            d = (b - base).astype(float)
            t = np.outer(T8[v], T8[u]).astype(float) / (8 * 128)
            k = float((d * t).sum() / (t * t).sum())
            for val in {int(np.floor(k)) + i for i in range(-6, 7)}:
                if val and np.array_equal(np.clip(single(v, u, val, dc), 0, 255), b):
                    return v, u, val
    return None
