# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Every code of MPEG-4's two coefficient tables, alone (or, not last, before a 1 at the next place), in a key frame's
luma block and in a chroma block, at two quantisers, against Windows: which table each kind of block reads (the intra
table luma, the inter one chroma), and that the H.263 dequantisation and the MPEG-2 reference transform are Windows'.

    py -3.11 code_check.py [version]"""
import sys
import numpy as np
import m2lib as M2, m2key as K


def frame(version, q, block, bits, dc0):
    """A one-macroblock key frame: block `block` carries the coefficient bits; DC differences dc0 for block 0."""
    coded = [k == block for k in range(6)]
    cbpc, cbpy = coded[4] * 2 + coded[5], coded[0] * 8 + coded[1] * 4 + coded[2] * 2 + coded[3]
    mb = (K.E.MCBPC_I[(3, cbpc)] if version == 1 else K.CBPC_I[cbpc] + '0') + K.E.CBPY[cbpy]
    for k in range(6):
        mb += K.dc_bits(dc0 if k == 0 else 0, k >= 4) + (bits if k == block else '')
    return K.i_header(q, 23, version) + mb


def main():
    version = int(sys.argv[1]) if len(sys.argv) > 1 else 2
    tag = 'MPG4' if version == 1 else 'MP42'
    for q in (4, 13):
        for block in (0, 4):
            for name, t in K.TABLES.items():
                bad = n = 0
                for (last, run, a), code in sorted(t.code.items()):
                    if last == 0:
                        if run + 2 > 63:
                            continue
                        bits, coefs = code + '0' + t.code[(1, 0, 1)] + '0', [(1 + run, a), (2 + run, 1)]
                    else:
                        bits, coefs = code + '1', [(1 + run, -a)]
                    dc0 = 1 + n % 9
                    fr, _, _ = M2.decode([frame(version, q, block, bits, dc0)], 16, 16, tag)
                    F = np.zeros(64, np.int64)
                    F[0] = 8 * (128 + (dc0 if block == 0 else 0))
                    for pos, lev in coefs:
                        F[K.ZIGZAG[pos]] = K.E.dequant_h263(lev, q)
                    want = np.clip(K.IF.mpeg2_ref(F.reshape(8, 8)), 0, 255)
                    got = fr[0][0][:8, :8] if block == 0 else fr[0][1][:8, :8] if fr else None
                    n += 1
                    bad += got is None or not np.array_equal(got.astype(int), want)
                print('v%d q %2d %-6s block, %s table: %3d of %d codes exact' % (version, q, 'luma' if block == 0 else
                                                                                 'chroma', name, n - bad, n))


if __name__ == '__main__':
    main()
