# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Hand-built intra frames for the walkers: every block flat at 128 but the one under test.

A frame is w x h; macroblock 0's block `blk` carries the bits under test after its DC. Quant qp, H.263
quantisation (odd qp: |F| = qp (2|L| + 1), even: one less). DC levels are all 1024 / dc_scaler, so every
DC difference is 0."""
import numpy as np
from mp4vlib import Bits, Vol, vos_vo_vol, vop_header, decode

LUMA_DC0 = '011'   # dct_dc_size_luminance 0
CHROMA_DC0 = '11'  # dct_dc_size_chrominance 0
CBPY = {0: '0011', 15: '11'}  # known so far: none and all (intra)
ZIGZAG = [0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14,
          21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53,
          60, 61, 54, 47, 55, 62, 63]


def dc_scaler(qp, chroma):
    if chroma:
        return 8 if qp <= 4 else (qp + 13) // 2 if qp <= 24 else qp - 6
    return 8 if qp <= 4 else 2 * qp if qp <= 8 else qp + 8 if qp <= 24 else 2 * qp - 16


def build(test_bits, qp=8, blk=0, cbpy_code=None, cbpc_code='1', w=64, h=32, vol=None, blocks=None):
    """cbpy_code: the cbpy bits for macroblock 0. blocks: {block: bits} for several blocks of macroblock 0
    (else test_bits in block blk)."""
    blocks = blocks if blocks is not None else {blk: test_bits}
    v = vol or Vol(w, h)
    b = vos_vo_vol(v)
    vop_header(v, 'I', 0, qp, b=b)
    for mb in range((w // 16) * (h // 16)):
        b.code(cbpc_code if mb == 0 else '1')
        b.put(0, 1)  # ac_pred_flag
        b.code(cbpy_code if mb == 0 and cbpy_code else '0011')
        for k in range(6):
            b.code(CHROMA_DC0 if k >= 4 else LUMA_DC0)
            if mb == 0 and k in blocks:
                b.code(blocks[k])
    b.stuff()
    return b.bytes()


def run(test_bits, **kw):
    """The decoded frame's luma (or None if Windows gave no frame) and chroma."""
    w, h = kw.get('w', 64), kw.get('h', 32)
    f, _, _, _ = decode([build(test_bits, **kw)], w, h)
    return f[0] if f else None


def idct_float(F):
    """8x8 inverse DCT in doubles (the definition)."""
    c = np.array([[np.sqrt(0.5) if u == 0 else 1.0 for u in range(8)]])
    k = np.cos(np.outer(2 * np.arange(8) + 1, np.arange(8)) * np.pi / 16) * c  # [x, u]
    return k @ F @ k.T / 4


def dequant(level, qp):
    if level == 0:
        return 0
    m = qp * (2 * abs(level) + 1) - (0 if qp % 2 else 1)
    return m if level > 0 else -m


def block_of(coefs, qp, chroma=False):
    """Pixels of an intra block with DC 1024 and these (zigzag position, level) coefficients."""
    F = np.zeros(64)
    F[0] = 1024
    for pos, lev in coefs:
        F[ZIGZAG[pos]] = dequant(lev, qp)
    return np.clip(np.floor(idct_float(F.reshape(8, 8)) + 0.5), 0, 255)
