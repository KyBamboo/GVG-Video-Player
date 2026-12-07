# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The inverse transforms on random blocks of several coefficients: Windows' decoder against the model in inter_scan.py.

  python tx_check.py [BLOCKS]     for each shape: blocks tried, samples that differ, and where in the block
"""
import json, sys
import numpy as np
import wmvlab as L, inter_scan as I, mv_codes as V

SCAN = json.load(open(I.DATA))
HALF = 1
CFG = {'8x8': (0, '', 8, 8), '8x4': (1, '11', 8, 4), '4x8': (2, '11', 4, 8), '4x4': (3, I.SUB[8], 4, 4)}

def block_bits(coefs, n):
    """Run/level through the escape's fixed lengths: the first says level 7, run 6 bits."""
    s = ''
    pos = 0
    first = True
    items = sorted(coefs.items())
    for i, (p, lv) in enumerate(items):
        last = i == len(items) - 1
        s += I.ESC + '00' + ('1' if last else '0')
        if first:
            s += '111' + '11'
            first = False
        s += L.ub(p - pos, 6) + ('1' if lv < 0 else '0') + L.ub(abs(lv), 7)
        pos = p + 1
    return s

def model(w, h, c, row_round=4, col_round=64):
    Tw, Th = (I.T8 if w == 8 else I.T4), (I.T8 if h == 8 else I.T4)
    a = (c @ Tw + row_round) >> 3
    o = np.zeros((h, w), dtype=int)
    for y in range(h):
        o[y] = (a.T @ Th[:, y] + col_round + (1 if h == 8 and y >= 4 else 0)) >> 7
    return o

def run(shape, blocks, rng):
    ttfrm, sub, w, h = CFG[shape]
    key = {'8x8': '8x8', '8x4': '8x4_top', '4x8': '4x8_left', '4x4': '4x4_0'}[shape]
    scan = SCAN[key]
    bad, where = 0, np.zeros((h, w), dtype=int)
    worst = None
    for _ in range(blocks):
        count = int(rng.integers(1, min(10, w * h)))
        positions = rng.choice(w * h, count, replace=False)
        coefs = {int(p): int(rng.integers(1, 40)) * (1 if rng.integers(2) else -1) for p in positions}
        for p in list(coefs):
            if np.hypot(*scan[p]) > 7:  # keep it from clipping
                coefs[p] = int(np.sign(coefs[p])) * min(abs(coefs[p]), 12)
        hdr = I.hdr(ttfrm)
        at = 2 + 1 + 5  # the half step bit
        hdr = hdr[:at] + str(HALF) + hdr[at + 1:]
        s = hdr + '1' * I.K + '0' + '010' + I.CODE[32] + sub + block_bits(coefs, w * h) + '1' * (V.MBW * V.MBH - I.K - 1)
        fr, fails = L.decode(I.PRIV, [I.FLAT, L.to_bytes(s)], V.W_, V.H_)
        if len(fr) < 2:
            print('no frame')
            continue
        y0, x0 = V.MY * 16, V.MX * 16
        d = fr[1][0][y0:y0 + h, x0:x0 + w].astype(int) - I.REF[y0:y0 + h, x0:x0 + w]
        c = np.zeros((h, w), dtype=int)
        for p, lv in coefs.items():
            u, v = scan[p]
            c[v, u] = lv * (2 * I.PQ + HALF)
        m = model(w, h, c)
        clipped = (fr[1][0][y0:y0 + h, x0:x0 + w] == 0).any() or (fr[1][0][y0:y0 + h, x0:x0 + w] == 255).any()
        if not clipped and not np.array_equal(m, d):
            bad += 1
            where += (m != d)
            if worst is None:
                worst = (c.copy(), m.copy(), d.copy())
    print(shape, blocks, 'blocks,', bad, 'differ; samples by position:')
    print(where)
    if worst is not None:
        print('coefficients\n', worst[0], '\nmodel - Windows\n', worst[1] - worst[2])

if __name__ == '__main__':
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 400
    rng = np.random.default_rng(3)
    np.set_printoptions(linewidth=150)
    for s in CFG:
        run(s, n, rng)
