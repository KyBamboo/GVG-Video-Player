# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Hand-built P frames for the probes: a reference I frame of flat 8x8 tiles (quant 2: each DC level is the pixel
value, which every IDCT gets exactly), then a P frame whose macroblocks are written by a callback.

Hypothesised P macroblock syntax: not_coded (1: skipped, copied); mcbpc (P table); ac_pred_flag if intra;
cbpy (for inter macroblocks the complement of the intra meaning, as H.263); dquant if the type says; vectors
(mvd x, mvd y, each a code and, for f_code > 1, residual bits); the blocks (inter: coefficients from position 0
with the inter table)."""
import numpy as np
from mp4vlib import Bits, Vol, vos_vo_vol, vop_header, decode
import enc


def tiles(rng, w, h):
    """Random flat tiles for the reference: (y, u, v) levels per 8x8 block."""
    return (rng.integers(0, 256, (h // 8, w // 8)), rng.integers(0, 256, (h // 16, w // 16)),
            rng.integers(0, 256, (h // 16, w // 16)))


def iframe(v, t, b):
    """The reference: flat tiles t at quant 2 (DC scaler 8)."""
    mbs = []
    for my in range(v.h // 16):
        row = []
        for mx in range(v.w // 16):
            blocks = []
            for k in range(6):
                L = np.zeros(64, int)
                L[0] = t[0][2 * my + k // 2, 2 * mx + k % 2] if k < 4 else t[k - 3][my, mx]
                blocks.append(L)
            row.append(dict(qp=2, ac_pred=False, blocks=blocks))
        mbs.append(row)
    fr = enc.IFrame(v, mbs, 2)
    fr.encode(b)
    return fr.picture


def reference_picture(t):
    return [np.kron(t[i], np.ones((8, 8), int)) for i in range(3)]


def run(v, t, write_p, qp=2, fcode=1, rounding=0, extra_units=()):
    """Decodes the I frame then the P frame (write_p(bits) writes its macroblocks). Returns the P frame's
    planes or None."""
    b = vos_vo_vol(v)
    iframe(v, t, b)
    unit_i = b.bytes()
    p = Bits()
    vop_header(v, 'P', 1, qp, fcode_f=fcode, rounding=rounding, b=p)
    write_p(p)
    p.stuff()
    f, *_ = decode([unit_i, p.bytes()] + list(extra_units), v.w, v.h)
    if len(f) < 2:
        return None
    return [x.astype(int) for x in f[1]]
