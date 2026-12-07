# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Random WMV 7 key frames (2x2 macroblocks, random quantiser, DC differences and AC from luma table 0 and chroma
table 0, no AC prediction) against the model: Windows' pictures and the model's, sample by sample. The model uses
the exact inverse transform rounded and H.263 dequantisation; DC by its scale and the corner predictor.

  python idct_check.py [FRAMES] [SEED]
"""
import json, os, random, sys
import numpy as np
import w8lib as L, w7lab as K, w7model as M

n = int(sys.argv[1]) if len(sys.argv) > 1 else 100
rng = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 1)
LUMA, CHROMA = M.RandomBlocks('intra_luma0', rng), M.RandomBlocks('intra_chroma0', rng)
DCC = {k: {v: c for c, v in M.DCJ[k + '0']['codes'].items()} for k in ('luma', 'chroma')}


def dc_bits(kind, d):
    return DCC[kind][abs(d)] + ('' if d == 0 else ('0' if d > 0 else '1'))


def predict_dc(dcs, bx, by, pred0):
    """MPEG-4 style: from the left (a) or top (c) by the gradients around the top-left (b)."""
    a, b, c = dcs.get((bx - 1, by), pred0), dcs.get((bx - 1, by - 1), pred0), dcs.get((bx, by - 1), pred0)
    return c if abs(a - b) < abs(b - c) else a


worst, bad = 0, 0
for t in range(n):
    q = rng.randrange(1, 32)
    p0 = M.dc_pred0(q)
    mbs, planes = [], [np.zeros((32, 32), int), np.zeros((16, 16), int), np.zeros((16, 16), int)]
    dcs = [{}, {}, {}]
    for k in range(4):
        mbx, mby = k % 2, k // 2
        blocks = []
        for i in range(6):
            kind = 'luma' if i < 4 else 'chroma'
            d = rng.randrange(-6, 7)
            ac_bits, coefs = '', {}
            if rng.randrange(2):
                ac_bits, coefs = (LUMA if i < 4 else CHROMA).block()
                if ac_bits is None:
                    ac_bits, coefs = '', {}
            pl = 0 if i < 4 else i - 3
            bx, by = (2 * mbx + (i & 1), 2 * mby + (i >> 1)) if i < 4 else (mbx, mby)
            level = predict_dc(dcs[pl], bx, by, p0) + d
            dcs[pl][(bx, by)] = level
            c = np.zeros((8, 8))
            c[0, 0] = level * M.dc_scale(q)
            for (v, u), lv in coefs.items():
                c[v, u] = M.dequant_ac(lv, q)
            pix = np.clip(M.idct_exact(c), 0, 255)
            planes[pl][by * 8:by * 8 + 8, bx * 8:bx * 8 + 8] = pix
            blocks.append((dc_bits(kind, d), ac_bits))
        mbs.append((0, blocks))
    f, _ = K.i_frame(K.mb_bits(mbs, 2), w=32, h=32, q=q, kbit=40, slice_code=23, rl=0, rl_chroma=0)
    if f is None:
        bad += 1
        print('frame %d (q %d): broken' % (t, q))
        continue
    diff = max(int(np.abs(f[i].astype(int) - planes[i]).max()) for i in range(3))
    worst = max(worst, diff)
    if diff:
        bad += 1
        if bad <= 5:
            where = [(i, np.argwhere(f[i].astype(int) != planes[i])[:3].tolist()) for i in range(3)
                     if (f[i].astype(int) != planes[i]).any()]
            print('frame %d (q %d): differs by up to %d at %s' % (t, q, diff, where))
print('%d of %d frames exact; largest difference %d' % (n - bad, n, worst))
