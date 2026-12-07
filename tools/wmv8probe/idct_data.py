# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Collects blocks for fitting Windows' inverse transform: random 2x2-macroblock key frames as in idct_check.py, each
block's dequantised coefficients (raster, DC included) and Windows' 8x8 output, to data/idct_blocks.npz.

  python idct_data.py [FRAMES] [SEED]
"""
import os, random, sys
import numpy as np
import w8lib as L, w7lab as K, w7model as M
from idct_check import dc_bits, predict_dc

n = int(sys.argv[1]) if len(sys.argv) > 1 else 300
rng = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 7)
LUMA, CHROMA = M.RandomBlocks('intra_luma0', rng), M.RandomBlocks('intra_chroma0', rng)
coefs_all, outs_all = [], []
for t in range(n):
    q = rng.randrange(1, 32)
    p0 = M.dc_pred0(q)
    mbs, cs, where = [], [], []
    dcs = [{}, {}, {}]
    for k in range(4):
        mbx, mby = k % 2, k // 2
        blocks = []
        for i in range(6):
            kind = 'luma' if i < 4 else 'chroma'
            d = rng.randrange(-6, 7)
            ac_bits, coefs = (LUMA if i < 4 else CHROMA).block(10)
            if ac_bits is None:
                ac_bits, coefs = '', {}
            pl = 0 if i < 4 else i - 3
            bx, by = (2 * mbx + (i & 1), 2 * mby + (i >> 1)) if i < 4 else (mbx, mby)
            level = predict_dc(dcs[pl], bx, by, p0) + d
            dcs[pl][(bx, by)] = level
            c = np.zeros((8, 8), int)
            c[0, 0] = level * M.dc_scale(q)
            for (v, u), lv in coefs.items():
                c[v, u] = M.dequant_ac(lv, q)
            cs.append(c)
            where.append((pl, by * 8, bx * 8))
            blocks.append((dc_bits(kind, d), ac_bits))
        mbs.append((0, blocks))
    f, _ = K.i_frame(K.mb_bits(mbs, 2), w=32, h=32, q=q, kbit=40, slice_code=23, rl=0, rl_chroma=0)
    if f is None:
        print('frame %d broken' % t)
        continue
    for c, (pl, y, x) in zip(cs, where):
        coefs_all.append(c)
        outs_all.append(f[pl][y:y + 8, x:x + 8].astype(int))
np.savez(os.path.join(L.DATA, 'idct_blocks.npz'), coefs=np.array(coefs_all), outs=np.array(outs_all))
print('%d blocks' % len(coefs_all))
