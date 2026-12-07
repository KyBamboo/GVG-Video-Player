# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Overlap smoothing in interlaced frame I pictures: random pictures (ifuzz.IGen) at a quantiser of 9 or more, where
smoothing is on and no flag for it is coded, decoded by Windows with OVERLAP 1 and 0; models of the smoothing tried on
the second against the first.

  python ov_ifr.py [--seeds N]
"""
import sys
import numpy as np
import wmvlib as W, ifuzz as Z, ilab as I

def pair(seed, w=64, h=64, **cfg):
    g = Z.IGen(w, h, seed, overlap=1, **cfg)
    g.pq_fixed = 9 + seed % 20
    units, kinds = g.stream(1)
    a, _, _, _ = W.decode('WVC1', w, h, g.priv, units)
    u, _, _, _ = W.decode('WVC1', w, h, I.priv(w, h, overlap=0), units)
    return g, a[0], u[0]

def smooth(p, i, across, along, n):
    """smooth_edge of vc1.c on a flat int array: the edge between p[i - across] and p[i], n lines along."""
    rnd = 0
    for k in range(n):
        j = i + k * along
        a, b, c, e = p[j - 2 * across], p[j - across], p[j], p[j + across]
        d1 = (a - e + 3 + rnd) >> 3
        d2 = (a - e + b - c + 4 - rnd) >> 3
        p[j - 2 * across] = a - d1
        p[j - across] = b - d2
        p[j] = c + d2
        p[j + across] = e + d1
        rnd ^= 1

def model(u, fieldtx, mbw, mbh, luma, hmode, rnd_by_field=False):
    img = u.astype(np.int64).copy()
    h, w = img.shape
    flat = img.reshape(-1)
    n = 16 if luma else 8
    for y in range(0, h, 8):
        for x in range(8, w, 8):
            if rnd_by_field:
                for par in (0, 1):
                    smooth(flat, (y + par) * w + x, 1, 2 * w, 4)
            else:
                smooth(flat, y * w + x, 1, w, 8)
    for mby in range(mbh):
        for mbx in range(mbw):
            ft = fieldtx[mby * mbw + mbx]
            for x in range(mbx * n, mbx * n + n, 8):
                if hmode == 'frame':
                    for y in ([mby * n] if mby else []) + ([mby * n + 8] if luma else []):
                        smooth(flat, y * w + x, w, 1, 8)
                elif hmode == 'fields':
                    ys = ([mby * n] if mby else []) + ([mby * n + 8] if luma and not ft else [])
                    for y in ys:
                        for par in (0, 1):
                            smooth(flat, (y + par) * w + x, 2 * w, 1, 8)
                elif hmode == 'frame mbs only':
                    ys = ([mby * n] if mby else []) + ([mby * n + 8] if luma and not ft else [])
                    for y in ys:
                        smooth(flat, y * w + x, w, 1, 8)
                elif hmode == 'none':
                    pass
    return np.clip(img, 0, 255)

if __name__ == '__main__':
    a_ = sys.argv[1:]
    n = int(a_[a_.index('--seeds') + 1]) if '--seeds' in a_ else 6
    data = [pair(s) for s in range(1, n + 1)]
    for hmode in ('frame', 'fields', 'frame mbs only', 'none'):
        for rbf in (False, True):
            good = [0, 0, 0]
            for g, a, u in data:
                for c in range(3):
                    m = model(u[c], g.fieldtx, g.mbw, g.mbh, c == 0, hmode, rbf)
                    good[c] += np.array_equal(m, a[c].astype(int))
            print('horizontal edges %-15s vertical %-12s: luma %d of %d, Cb %d, Cr %d' % (hmode, 'by fields' if rbf else 'all lines', good[0], n, good[1], good[2]))
