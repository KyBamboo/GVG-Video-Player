# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The loop filter of interlaced frame P pictures with transform types: models of the edges inside split transform
blocks, on top of the block edges (lf_ifr.py's, and macroblocks of field vectors without coefficients by fields),
tried on GVG's unfiltered pictures against Windows' (lf_ifp.run).

  python lf_ifp3.py [--seeds N]
"""
import sys, itertools
import numpy as np
import lf_ifp as L

def hgroup(img, x, y, step, pq):
    L.group_h(img, x, y, step, pq)

def vgroup_field(img, x, y, par, pq):
    L.group_v(img, x, y, par, pq)

def vgroup_frame(img, x, y, pq):
    w = img.shape[1]
    flat = img.reshape(-1)
    base = y * w + x
    if L.line(flat, base + 2 * w, 1, pq):
        for k in (0, 1, 3):
            L.line(flat, base + k * w, 1, pq)

def model(U, info, mbw, mbh, pq, luma, hvar, vvar, halves, plane):
    n = 16 if luma else 8
    img = np.pad(U.astype(int), ((0, 16), (0, 0)), mode='edge')
    blocks = list(range(4)) if luma else [plane + 3]
    def halves_h(pat):  # left, right halves of a horizontal internal edge
        return [h for h, bits in ((0, 10), (4, 5)) if (pat & bits if halves == 'pat' else pat)]
    def halves_v(pat):
        return [h for h, bits in ((0, 12), (1, 3)) if (pat & bits if halves == 'pat' else pat)]
    # horizontal: block edges, then those inside blocks
    for mby in range(mbh):
        for mbx in range(mbw):
            m = info[mby * mbw + mbx]
            ftx = luma and m['direct']
            x0 = mbx * n
            for par in (0, 1):
                if mby:
                    for x in range(x0, x0 + n, 4):
                        hgroup(img, x, mby * n + par, 2, pq)
                if luma and not ftx:
                    for x in range(x0, x0 + n, 4):
                        hgroup(img, x, mby * n + 8 + par, 2, pq)
    for mby in range(mbh):
        for mbx in range(mbw):
            m = info[mby * mbw + mbx]
            ftx = luma and m['direct']
            for b in blocks:
                if not m['split'][b] & 1:
                    continue
                col, row = (b & 1, b >> 1) if luma else (0, 0)
                x0 = mbx * n + col * 8
                for h in halves_h(m['pat'][b]):
                    if hvar == 'none' or (hvar == 'ftxonly' and not ftx):
                        continue
                    if ftx:
                        hgroup(img, x0 + h, mby * 16 + row + 8, 2, pq)
                    elif hvar == 'field':
                        for par in (0, 1):
                            hgroup(img, x0 + h, mby * n + row * 8 + 4 + par, 2, pq)
                    else:
                        hgroup(img, x0 + h, mby * n + row * 8 + 4, 1, pq)
    # vertical: block edges, then those inside blocks
    for y in range(0, mbh * n, 8):
        for x in range(8, mbw * n, 8):
            for par in (0, 1):
                vgroup_field(img, x, y, par, pq)
    for mby in range(mbh):
        for mbx in range(mbw):
            m = info[mby * mbw + mbx]
            ftx = luma and m['direct']
            for b in blocks:
                if not m['split'][b] & 2:
                    continue
                col, row = (b & 1, b >> 1) if luma else (0, 0)
                x = mbx * n + col * 8 + 4
                hv = halves_v(m['pat'][b])
                if vvar == 'none':
                    continue
                if ftx:
                    for vh in hv:
                        vgroup_field(img, x, mby * 16 + vh * 8, row, pq)
                elif vvar == 'field':
                    if hv:
                        for par in (0, 1):
                            vgroup_field(img, x, mby * n + row * 8, par, pq)
                else:
                    for vh in hv:
                        vgroup_frame(img, x, mby * n + row * 8 + vh * 4, pq)
    return img[:U.shape[0]]

if __name__ == '__main__':
    a = sys.argv[1:]
    n = int(a[a.index('--seeds') + 1]) if '--seeds' in a else 10
    data = [L.run(s, dict(p=1, loop=1)) for s in range(1, n + 1)]
    for hvar, vvar in itertools.product(('ftxonly', 'field'), ('field', 'frame')):
        good = [0, 0, 0]
        for A, U, info, pq in data:
            for c in range(3):
                good[c] += np.array_equal(model(U[c], info, 4, 4, pq, c == 0, hvar, vvar, 'pat', c), A[c].astype(int))
        print('inside blocks: horizontal %-5s vertical %-5s: luma %d, Cb %d, Cr %d of %d' % (hvar, vvar, *good, n))
