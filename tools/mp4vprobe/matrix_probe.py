# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""MPEG quantisation (quant_type 1): the default matrices, measured weight by weight, and the dequantisation.

Hypotheses: intra AC F = 2 L W Q / 16, inter F = (2 L + sign L) W Q / 16 (both truncated toward 0), clipped to
[-2048, 2047], then mismatch control (the sum of all 64 made odd by moving F[7][7] by one); the intra DC as with
H.263 quantisation (level x dc_scaler).

Intra: block 0 of an I frame holds one coefficient at each position in turn; inter: block 0 of a P frame over a
flat reference. The weight is the one (1-255) whose block fits."""
import json, os, sys
import numpy as np
import ifr, vlc, pfr
from mp4vlib import Vol, vos_vo_vol, vop_header, decode, Bits

HERE = os.path.dirname(os.path.abspath(__file__))
T_INTRA = vlc.intra()
T_INTER = vlc.Table('tcoef_inter.json')
QP = 12
LEVEL = 5


def dequant_mpeg(L, w, qp, intra):
    if L == 0:
        return 0
    a = (2 * abs(L) + (0 if intra else 1)) * w * qp // 16
    return a if L > 0 else -a


def mismatch(F):
    F = F.copy()
    if F.sum() % 2 == 0:
        F[63] += -1 if F[63] % 2 else 1
    return F


def block(F, base):
    return np.clip(base + np.floor(ifr.idct_float(F.reshape(8, 8)) + 0.5), 0, 255)


def intra_block(pos, vol):
    b = vos_vo_vol(vol)
    vop_header(vol, 'I', 0, QP, b=b)
    for mb in range((vol.w // 16) * (vol.h // 16)):
        b.code('1')
        b.put(0, 1)
        b.code('00010' if mb == 0 else '0011')
        for k in range(6):
            b.code('11' if k >= 4 else '011')
            if mb == 0 and k == 0:
                b.code(T_INTRA.event(1, pos - 1, LEVEL))
    b.stuff()
    f, *_ = decode([b.bytes()], vol.w, vol.h)
    return f[0][0][:8, :8].astype(int) if f else None


def inter_block(pos, vol):
    flat = (np.full((vol.h // 8, vol.w // 8), 128), np.full((vol.h // 16, vol.w // 16), 128),
            np.full((vol.h // 16, vol.w // 16), 128))

    def write(p):
        p.put(0, 1); p.code('1'); p.code('1011'); p.code('1'); p.code('1')
        p.code(T_INTER.event(1, pos, LEVEL))
        for _ in range((vol.w // 16) * (vol.h // 16) - 1):
            p.put(1, 1)
    out = pfr.run(vol, flat, write, qp=QP)
    return out[0][:8, :8] if out is not None else None


def weight(got, raster, intra):
    best = (1e9, None)
    for w in range(1, 256):
        F = np.zeros(64, int)
        F[raster] = dequant_mpeg(LEVEL, w, QP, intra)
        if intra:
            F[0] = 1024
        F = np.clip(F, -2048, 2047)
        e = float(((block(mismatch(F), 0 if intra else 128) - got) ** 2).sum())
        best = min(best, (e, w))
    return best


def main():
    vol = Vol(64, 32, quant_type=1)
    out = {}
    for name, intra, fn in (('intra', True, intra_block), ('inter', False, inter_block)):
        m = [0] * 64
        worst = 0
        for pos in range(1 if intra else 0, 64):
            got = fn(pos, vol)
            if got is None:
                print('%s position %d: no frame' % (name, pos))
                continue
            e, w = weight(got, ifr.ZIGZAG[pos], intra)
            worst = max(worst, e)
            m[ifr.ZIGZAG[pos]] = w
        out[name] = m
        print('default %s matrix (raster order; worst fit %d):' % (name, worst))
        for r in range(8):
            print('   ', m[8 * r:8 * r + 8])
    json.dump(out, open(os.path.join(HERE, 'data', 'default_matrices.json'), 'w'))


if __name__ == '__main__':
    main()
