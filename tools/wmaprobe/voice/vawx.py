# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Crafted AW frames (type 2) for probes: fields chosen at random, n0 (train pulses in block 0) from the start-code
hypothesis to size the first field."""
import numpy as np
import vparse as P, vaw

def frame(rng, fmt, L, pitch_code, code=None, gain=6, val=None, aidx=None, sign=None):
    cur = min(fmt.min_pitch + pitch_code, fmt.max_pitch - 1)
    off = vaw.START[code]
    o = off
    while o < 0:
        o += cur
    n0 = (cur - 1 + 80 - o) // cur
    ext = code >= 54
    blocks = []
    for b in range(2):
        ab = 5 - 2 * b if n0 > 0 else 4
        blocks.append(dict(aidx=int(rng.integers(1 << ab)) if aidx is None else aidx[b], aidx_bits=ab,
                           sign=int(rng.integers(2)) if sign is None else sign[b],
                           val=int(rng.integers(1 << (12 - 2 * (ext and b == 0)))) if val is None else val[b],
                           gain=gain if np.isscalar(gain) else gain[b]))
    return dict(type=2, lsp=L, pitch=pitch_code, code=code, blocks=blocks, n0=n0, cur=cur)
