# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""First contact: an intra frame of flat 8x8 blocks, every block only its DC, through Windows' decoder.

Hypotheses under test: the VOS/VO/VOL/VOP headers in mp4vlib, an I macroblock as mcbpc '1' (intra, no chroma
coefficients), ac_pred_flag, cbpy '0011' (none), then each block's DC size and difference; DC prediction from the
left or above neighbour by the gradient rule, 1024 outside; at quant 2 the DC scaler is 8, so a DC level is the
pixel value."""
import sys
import numpy as np
from mp4vlib import Bits, Vol, vos_vo_vol, vop_header, decode

LUMA = ['011', '11', '10', '010', '001', '0001', '00001', '000001', '0000001', '00000001', '000000001',
        '0000000001', '00000000001']
CHROMA = ['11', '10', '01', '001', '0001', '00001', '000001', '0000001', '00000001', '000000001', '0000000001',
          '00000000001', '000000000001']


def put_dc(b, diff, chroma):
    size = abs(diff).bit_length()
    b.code((CHROMA if chroma else LUMA)[size])
    if size:
        b.put(diff if diff > 0 else diff + (1 << size) - 1, size)
        if size > 8:
            b.put(1, 1)


def intra_frame(v, blocks_y, blocks_u, blocks_v):
    """blocks_*: DC levels per 8x8 block (2-D arrays); quant 2, prediction worked out here."""
    b = vos_vo_vol(v)
    vop_header(v, 'I', 0, 2, b=b)
    mw, mh = v.w // 16, v.h // 16
    planes = [blocks_y, blocks_u, blocks_v]

    def level(p, by, bx):
        if by < 0 or bx < 0:
            return 128  # 1024 / 8
        return planes[p][by, bx]

    for my in range(mh):
        for mx in range(mw):
            b.code('1')  # mcbpc: intra, cbpc 00
            b.put(0, 1)  # ac_pred_flag
            b.code('0011')  # cbpy: none
            for k in range(6):
                if k < 4:
                    p, by, bx = 0, 2 * my + k // 2, 2 * mx + k % 2
                else:
                    p, by, bx = k - 3, my, mx
                fa, fb, fc = level(p, by, bx - 1), level(p, by - 1, bx - 1), level(p, by - 1, bx)
                pred = fc if abs(fa - fb) < abs(fb - fc) else fa
                put_dc(b, int(planes[p][by, bx]) - int(pred), k >= 4)
    b.stuff()
    return b.bytes()


def main():
    v = Vol(176, 144)
    rng = np.random.default_rng(int(sys.argv[1]) if len(sys.argv) > 1 else 1)
    flat = '--flat' in sys.argv
    by = np.full((18, 22), 100) if flat else rng.integers(16, 236, (18, 22))
    bu = np.full((9, 11), 128) if flat else rng.integers(16, 241, (9, 11))
    bv = np.full((9, 11), 128) if flat else rng.integers(16, 241, (9, 11))
    unit = intra_frame(v, by, bu, bv)
    frames, times, fails, size = decode([unit], 176, 144)
    print('%d frames, %d failures, size %s' % (len(frames), fails, size))
    if not frames:
        return
    y, u, vv = frames[0]
    want_y = np.kron(by, np.ones((8, 8), int))
    want_u = np.kron(bu, np.ones((8, 8), int))
    want_v = np.kron(bv, np.ones((8, 8), int))
    for name, got, want in (('Y', y, want_y), ('U', u, want_u), ('V', vv, want_v)):
        d = np.abs(got.astype(int) - want)
        print('%s: max diff %d, blocks off %d of %d' % (name, d.max(), int((d.reshape(got.shape[0] // 8, 8, -1, 8).max(axis=(1, 3)) > 0).sum()),
                                                     got.size // 64))
    if (y.astype(int) != want_y).any():
        print('first rows of Y blocks, got:')
        print(y[::8, ::8][:3, :8])
        print('want:')
        print(by[:3, :8])


if __name__ == '__main__':
    main()
