# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""MPEG quantisation on random I and P frames: the default matrices (data/default_matrices.json) and loaded ones
(64 values in zigzag order in the VOL), against Windows within 1."""
import json, os, sys
import numpy as np
import intra_check, pcheck, pfr, ifr
from mp4vlib import Vol, vos_vo_vol, decode

HERE = os.path.dirname(os.path.abspath(__file__))
DEF = json.load(open(os.path.join(HERE, 'data', 'default_matrices.json')))


def raster_from_zigzag(z):
    r = [0] * 64
    for i, x in enumerate(z):
        r[ifr.ZIGZAG[i]] = x
    return r


def main():
    rng = np.random.default_rng(int(sys.argv[1]) if len(sys.argv) > 1 else 4)
    for loaded in (False, True):
        ok = n = 0
        for t in range(20):
            w, h = 16 * int(rng.integers(2, 6)), 16 * int(rng.integers(2, 5))
            if loaded:
                zi = [8] + [int(x) for x in rng.integers(4, 64, 63)]
                zp = [int(x) for x in rng.integers(4, 64, 64)]
                mats = (raster_from_zigzag(zi), raster_from_zigzag(zp))
                v = Vol(w, h, quant_type=1, intra_matrix=zi, inter_matrix=zp)
            else:
                mats = (DEF['intra'], DEF['inter'])
                v = Vol(w, h, quant_type=1)
            # an I frame of random levels, then a P frame with residuals
            fr = intra_check.random_frame(rng, w, h)
            for row in fr.mbs:  # realistic sizes: Windows' fixed-point IDCT overflows on several coefficients near 2047
                for m in row:
                    for L in m['blocks']:
                        L[1:] = np.clip(L[1:], -4, 4)
            fr.v = v
            fr.mpeg = mats
            unit_i = fr.encode()
            pf = pcheck.random_p(rng, v, True)
            for row in pf.mbs:  # likewise for the residual levels
                for m in row:
                    if 'coefs' in m:
                        m['coefs'] = [[(p, int(np.clip(l, -4, 4)) or 1) for p, l in c] for c in m['coefs']]
            pf.mpeg = mats
            unit_p = pf.encode(fr.picture)
            f, *_ = decode([unit_i, unit_p], w, h)
            n += 2
            if f:
                ok += max(int(np.abs(f[0][i].astype(int) - fr.picture[i]).max()) for i in range(3)) <= 1
            if len(f) > 1:
                worst = max(int(np.abs(f[1][i].astype(int) - pf.picture[i]).max()) for i in range(3))
                ok += worst <= 2  # the I frame's own +-1 can carry into the prediction
        print('%s matrices: %d of %d frames as the model says' % ('loaded' if loaded else 'default', ok, n))


if __name__ == '__main__':
    main()
