# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The loop filter of interlaced frame P pictures, block edges and the edges inside split transforms in one order:
horizontal ones top to bottom in each macroblock (by fields), then vertical ones left to right in each band of 8 lines
and each field. Tried on GVG's unfiltered pictures against Windows' (lf_ifp.run).

  python lf_ifp5.py [--seeds N] [--sparse]
"""
import sys
import numpy as np
import lf_ifp as L, lf_ifp3 as M

PAD = 16

def padded(U, how):
    u = U.astype(int)
    h = u.shape[0]
    if how == 'edge':
        return np.pad(u, ((PAD, PAD), (0, 0)), mode='edge')
    if how in ('zero', 'skip'):
        return np.pad(u, ((PAD, PAD), (0, 0)))
    top = np.array([u[(k % 2)] if (PAD - k) % 2 == 0 else u[1 - 0] for k in range(PAD)])
    rows = [u[(r & 1)] for r in range(-PAD, 0)] + list(u) + [u[h - 2 + ((r ^ h) & 1)] for r in range(h, h + PAD)]
    return np.array(rows)

SWAP = None  # None, 'all', 'ftx'
RULE4 = None  # {(kind, 'h'|'v'): rule} for 4x4 blocks, kind 'frame', 'field', 'chroma'; rule 'prog', 'swap', 'any', 'all'

def rule4(kind, d, pat, which):
    r = (RULE4 or {}).get((kind, d), 'swap' if d == 'h' else 'prog')
    if r == 'all':
        return True
    if r == 'any':
        return bool(pat)
    bits = {('h', 0): 10, ('h', 1): 5, ('v', 0): 12, ('v', 1): 3}[(d, which)]
    if r == 'swap':
        bits = {10: 5, 5: 10, 12: 3, 3: 12}[bits]
    return bool(pat & bits)
VSWAP = False

def model(U, info, mbw, mbh, pq, luma, plane, any_frame=True, how='edge'):
    n = 16 if luma else 8
    img = padded(U, how)[PAD:]  # (a view: rows above are reached by negative steps from row 0)
    full = padded(U, how)
    img = full
    blocks = list(range(4)) if luma else [plane + 3]
    for mby in range(mbh):
        for mbx in range(mbw):
            m = info[mby * mbw + mbx]
            ftx = luma and m['direct']
            x0 = mbx * n
            edges = []  # (line, x) of each 4-wide group, filtered within fields (step 2)
            if mby:
                edges += [(mby * n + par, x) for par in (0, 1) for x in range(x0, x0 + n, 4)]
            if luma and not ftx:
                edges += [(mby * n + 8 + par, x) for par in (0, 1) for x in range(x0, x0 + n, 4)]
            for b in blocks:
                col, row = (b & 1, b >> 1) if luma else (0, 0)
                if not m['split'][b] & 1:
                    continue
                kind4 = 'chroma' if not luma else 'field' if ftx else 'frame'
                for h, bits in ((0, 10), (4, 5)):
                    ok = rule4(kind4, 'h', m['pat'][b], h // 4) if m['split'][b] == 3 else m['pat'][b] & bits
                    if ok:
                        if ftx:
                            edges.append((mby * 16 + row + 8, x0 + col * 8 + h))
                        else:
                            edges += [(mby * n + row * 8 + 4 + par, x0 + col * 8 + h) for par in (0, 1)]
            for y, x in sorted(edges):
                if how == 'skip' and (y - 8 < 0 or y + 6 >= U.shape[0]):
                    continue
                M.hgroup(img, x, y + PAD, 2, pq)
    for mby in range(mbh):
        for band in range(n // 8):
            y = mby * n + band * 8
            for par in (0, 1):
                xs = set(range(8, mbw * n, 8))
                for mbx in range(mbw):
                    m = info[mby * mbw + mbx]
                    ftx = luma and m['direct']
                    for b in blocks:
                        col, row = (b & 1, b >> 1) if luma else (0, 0)
                        if not m['split'][b] & 2:
                            continue
                        x = mbx * n + col * 8 + 4
                        pat = m['pat'][b]
                        four = m['split'][b] == 3
                        if ftx:
                            if row == par and (rule4('field', 'v', pat, band) if four else pat & (12 if band == 0 else 3)):
                                xs.add(x)
                        elif row == band or not luma:
                            if (rule4('chroma' if not luma else 'frame', 'v', pat, 0) or rule4('chroma' if not luma else 'frame', 'v', pat, 1)) if four else pat:
                                xs.add(x)
                for x in sorted(xs):
                    M.vgroup_field(img, x, y + PAD, par, pq)
    return img[PAD:PAD + U.shape[0]]

if __name__ == '__main__':
    a = sys.argv[1:]
    n = int(a[a.index('--seeds') + 1]) if '--seeds' in a else 12
    cfg = dict(p=1, loop=1)
    if '--sparse' in a:
        cfg.update(skipmost=1, kinds=['1mv+cbp frame', '1mv+cbp field', '1mv0+cbp frame', '1mv0+cbp field'])
    data = [L.run(s, cfg) for s in range(1, n + 1)]
    for SWAP, VSWAP in (('all', False), ('all', True)):
      for how in ('skip',):
        good = [0, 0, 0]
        for A, U, info, pq in data:
            for c in range(3):
                good[c] += np.array_equal(model(U[c], info, 4, 4, pq, c == 0, c, how=how), A[c].astype(int))
        print('4x4 halves swapped %-4s, vertical too %s: luma %d, Cb %d, Cr %d of %d' % (SWAP, VSWAP, *good, n))
