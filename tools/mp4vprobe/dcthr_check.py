# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""intra_dc_vlc_thr: with the VOP's 3-bit threshold t, an intra macroblock whose quant is at or above the
threshold's quant (t: 1 never ... 7 always as hypothesised: thresholds 32, 13, 15, 17, 19, 21, 23, 0) codes its
DC with the AC coefficients (the intra table from position 0, the level the DC difference... or the DC level?).

Tested: random intra frames with each threshold; the DC, when coded with the AC, as hypothesis A: the DC
prediction difference as the position-0 level; B: the DC level itself (no DC prediction)."""
import sys
import numpy as np
import enc, ifr, vlc
from mp4vlib import Vol, vos_vo_vol, vop_header, decode

THR = [32, 13, 15, 17, 19, 21, 23, 0]  # the quant from which the DC goes with the AC, per 3-bit code


def frame(rng, w, h, t, hyp):
    v = Vol(w, h)
    T = vlc.intra()
    qp0 = int(rng.integers(5, 31))
    b = vos_vo_vol(v)
    vop_header(v, 'I', 0, qp0, dc_thr=t, b=b)
    pic = [np.zeros((h, w)), np.zeros((h // 2, w // 2)), np.zeros((h // 2, w // 2))]
    grids = [{}, {}, {}]
    qp = qp0
    for my in range(h // 16):
        for mx in range(w // 16):
            dq = 0
            if rng.random() < 0.4:
                dq = int(rng.choice([-2, -1, 1, 2]))
                if not 1 <= qp + dq <= 31:
                    dq = 0
            qp += dq
            with_ac = qp >= THR[t]
            coded, blocks = [], []
            for k in range(6):
                p, by, bx = (0, 2 * my + k // 2, 2 * mx + k % 2) if k < 4 else (k - 3, my, mx)
                chroma = k >= 4
                sc = enc.dc_scaler(qp, chroma)
                L = np.zeros(64, int)
                L[0] = int(rng.integers(30, 2040 // sc))
                for _ in range(int(rng.integers(0, 3))):
                    L[int(rng.integers(1, 64))] = int(rng.integers(-6, 7))
                g = grids[p]
                A, B, C = g.get((by, bx - 1)), g.get((by - 1, bx - 1)), g.get((by - 1, bx))
                fa, fb, fc = (A or 1024), (B or 1024), (C or 1024)
                pred = enc.div_round(fc if abs(fa - fb) < abs(fb - fc) else fa, sc)
                diff = int(L[0]) - pred
                g[(by, bx)] = int(L[0]) * sc
                coefs = [(i, int(L[ifr.ZIGZAG[i]])) for i in range(1, 64) if L[ifr.ZIGZAG[i]]]
                if with_ac:
                    first = diff if hyp == 'A' else int(L[0])
                    coefs = ([(0, first)] if first else []) + coefs
                    bits = T.block(coefs, start=0) if coefs else ''
                    coded.append(bool(coefs))
                    blocks.append((None, chroma, bits))
                else:
                    coded.append(bool(coefs))
                    blocks.append((diff, chroma, T.block(coefs) if coefs else ''))
                F = np.array([enc.dequant_h263(int(x), qp) for x in L], dtype=float)
                F[0] = int(L[0]) * sc
                pic[p][8 * by:8 * by + 8, 8 * bx:8 * bx + 8] = ifr.idct_float(np.clip(F, -2048, 2047).reshape(8, 8))
            cbpc = coded[4] * 2 + coded[5]
            cbpy = coded[0] * 8 + coded[1] * 4 + coded[2] * 2 + coded[3]
            b.code(enc.MCBPC_I[(4 if dq else 3, cbpc)])
            b.put(0, 1)
            b.code(enc.CBPY[cbpy])
            if dq:
                b.code(enc.DQUANT[dq])
            for diff, chroma, ac in blocks:
                if diff is not None:
                    enc.put_dc(b, diff, chroma)
                b.code(ac)
    b.stuff()
    return b.bytes(), [np.clip(np.floor(x + 0.5), 0, 255).astype(int) for x in pic]


rng = np.random.default_rng(int(sys.argv[1]) if len(sys.argv) > 1 else 1)
for hyp in ('A', 'B'):
    ok = 0
    for n in range(24):
        t = n % 8
        unit, want = frame(rng, 64, 48, t, hyp)
        f, *_ = decode([unit], 64, 48)
        if f and max(int(np.abs(f[0][i].astype(int) - want[i]).max()) for i in range(3)) <= 1:
            ok += 1
    print('hypothesis %s: %d of 24 frames (3 per threshold code) fit' % (hyp, ok))
