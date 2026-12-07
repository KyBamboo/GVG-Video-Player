# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Large coefficients: one escape-coded (third form) coefficient at a few places and levels at quantiser Q, in the
first luma block of a flat key frame. Windows' block against the model with the dequantised coefficient as it is,
and saturated to -2048..2047.

  python coef_limit.py [Q]
"""
import sys
import numpy as np
import w8lib as L, w7lab as K, w7model as M
import idct_fit as F

q = int(sys.argv[1]) if len(sys.argv) > 1 else 31
ESC = M.ACJ['intra_luma0']['escape']
p0, s = M.dc_pred0(q), M.dc_scale(q)
for pos_i, level in ((1, 20), (1, 33), (1, 40), (1, 60), (4, 33), (4, 50), (9, 40), (20, 60), (1, -40), (4, -60)):
    run = pos_i - 1
    e = M.Esc3(q, __import__('random').Random(0))
    e.ll, e.rl = 7, 6
    bits = ESC + '00' + e.bits(1, run, level)
    blocks = K.zero_blocks()
    blocks[0] = ('1', bits)
    f, _ = K.i_frame(K.mb_bits([(0, blocks)] + [(0, K.zero_blocks())] * 3, 2), w=32, h=32, q=q, kbit=40,
                     slice_code=23)
    res = []
    for sat in (False, True):
        c = np.zeros((8, 8), np.int64)
        c[0, 0] = p0 * s
        v = M.dequant_ac(level, q)
        if sat:
            v = max(-2048, min(2047, v))
        c[M.S0[pos_i]] = v
        model = np.clip(F.mpeg2_ref(c), 0, 255)
        res.append('broken' if f is None else int(np.abs(f[0][:8, :8].astype(int) - model).max()))
    print('place %2d level %4d (coefficient %6d): largest difference as it is %s, saturated %s' % (
        pos_i, level, M.dequant_ac(level, q), res[0], res[1]))
