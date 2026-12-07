# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""idct_fit.mpeg2_ref (Windows' WMV 7/8 inverse transform) over a batch of blocks at once in numpy int64 (no 32-bit
wrap: for the moderate values the probes use); idct(c) for c of shape (..., 8, 8)."""
import numpy as np
from idct_fit import W1, W2, W3, W5, W6, W7


def _pass(b, row):
    """One 1-D pass along the last axis; row pass (shift 8) or column pass (shift 14)."""
    b0, b1, b2, b3, b4, b5, b6, b7 = [b[..., i] for i in range(8)]
    if row:
        x0 = (b0 << 11) + 128
        x1 = b4 << 11
        x8 = W7 * (b1 + b7)
        x4 = x8 + (W1 - W7) * b1
        x5 = x8 - (W1 + W7) * b7
        x8 = W3 * (b5 + b3)
        x6 = x8 - (W3 - W5) * b5
        x7 = x8 - (W3 + W5) * b3
    else:
        x0 = (b0 << 8) + 8192
        x1 = b4 << 8
        x8 = W7 * (b1 + b7) + 4
        x4 = (x8 + (W1 - W7) * b1) >> 3
        x5 = (x8 - (W1 + W7) * b7) >> 3
        x8 = W3 * (b5 + b3) + 4
        x6 = (x8 - (W3 - W5) * b5) >> 3
        x7 = (x8 - (W3 + W5) * b3) >> 3
    x8 = x0 + x1
    x0 = x0 - x1
    if row:
        x1 = W6 * (b2 + b6)
        x2 = x1 - (W2 + W6) * b6
        x3 = x1 + (W2 - W6) * b2
    else:
        x1 = W6 * (b2 + b6) + 4
        x2 = (x1 - (W2 + W6) * b6) >> 3
        x3 = (x1 + (W2 - W6) * b2) >> 3
    x1 = x4 + x6
    x4 = x4 - x6
    x6 = x5 + x7
    x5 = x5 - x7
    x7 = x8 + x3
    x8 = x8 - x3
    x3 = x0 + x2
    x0 = x0 - x2
    x2 = (181 * (x4 + x5) + 128) >> 8
    x4 = (181 * (x4 - x5) + 128) >> 8
    s = 8 if row else 14
    return np.stack([(x7 + x1) >> s, (x3 + x2) >> s, (x0 + x4) >> s, (x8 + x6) >> s,
                     (x8 - x6) >> s, (x0 - x4) >> s, (x3 - x2) >> s, (x7 - x1) >> s], axis=-1)


def idct(c):
    c = np.asarray(c, dtype=np.int64)
    r = _pass(c, True)                        # rows: along u
    return np.swapaxes(_pass(np.swapaxes(r, -1, -2), False), -1, -2)


if __name__ == '__main__':
    import random
    import idct_fit as F
    rng = random.Random(1)
    for i in range(300):
        c = np.zeros((8, 8), int)
        for k in range(rng.randrange(1, 10)):
            c[rng.randrange(8), rng.randrange(8)] = rng.randrange(-600, 600)
        assert np.array_equal(idct(c), F.mpeg2_ref(c)), c
    print('300 random blocks: the same as idct_fit.mpeg2_ref')
