# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walks the code of six-flag tiles in bit planes through Windows' decoder: a P frame's skip plane, tile under test first
and the others known zero, each macroblock it leaves unskipped an intra macroblock with nothing coded (flat), so that the
output shows the tile's flags.

  python norm6_codes.py         writes data/norm6_codes.json, {code: value}, value bit y * 3 + x = the flag at x, y
                                of a tile 3 wide and 2 high
"""
import json, os, sys, time
import numpy as np
import wmvlib as W, wmvlab as L
import mv_codes as V

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, 'data', 'norm6_codes.json')
PRIV = L.seq()
INTRA = '001101'  # motion vector table 0: an intra macroblock without coefficients
EMPTY = INTRA + '0' + V.LUMA[0] * 4 + V.CHROMA[0] * 2

def header(plane_bits):
    return L.ub(1, 2) + '1' + L.ub(5, 5) + '0' + '0000' + plane_bits + L.ub(0, 2) + L.ub(0, 2) + '0' + '0'

def frame(tile_code, n, pad='0'):
    """A 6x6 frame: tiles (3 x 2) two across, three down; n macroblocks not skipped."""
    s = header('1' + '11' + tile_code + '1' * 5) + EMPTY * n
    fr, fails = L.decode(PRIV, [V.REF_UNIT, L.to_bytes(s, pad)], V.W_, V.H_)
    return fr[1] if len(fr) > 1 else None

def flags(f):
    """Which macroblocks show as not skipped: a 6x6 array; None if the frame is broken."""
    if f is None or (f[0].max() == 0 and f[1].max() == 0):
        return None
    a = np.zeros((6, 6), dtype=int)
    for y in range(6):
        for x in range(6):
            mb = f[0][y * 16:y * 16 + 16, x * 16:x * 16 + 16]
            same = np.array_equal(mb, V.REF[0][y * 16:y * 16 + 16, x * 16:x * 16 + 16])
            if same:
                continue
            if mb.min() != mb.max():
                return None
            a[y, x] = 1
    return a

def value_of(a):
    """The tile's value, or None if a macroblock outside the first tile shows."""
    b = a.copy()
    b[:2, :3] = 0
    if b.any():
        return None
    return sum(int(a[y, x]) << (y * 3 + x) for y in range(2) for x in range(3))

def walk():
    t0 = time.time()
    codes, tests = {}, 0
    frontier = ['0', '1']
    while frontier:
        if sum(2.0 ** -len(c) for c in codes) >= 1.0:
            break
        P = frontier.pop(0)
        hit = None
        for n in range(7):
            tests += 1
            a = flags(frame(P, n))
            if a is None or int(a.sum()) != n:
                continue
            v = value_of(a)
            if v is None or v in codes.values():
                continue
            a2 = flags(frame(P, n, '1'))
            if a2 is not None and np.array_equal(a, a2):
                hit = v
                break
        if hit is not None:
            codes[P] = hit
            print('  %s = %d (%d codes, %d tests, %.0f s)' % (P, hit, len(codes), tests, time.time() - t0), flush=True)
            continue
        if len(P) < max([10] + [len(c) for c in codes]) + 3:
            frontier += [P + '0', P + '1']
    print('tiles: %d codes (%d distinct), kraft %.6f, %d tests, %.0f s' % (len(codes), len(set(codes.values())), sum(2.0 ** -len(c) for c in codes), tests, time.time() - t0), flush=True)
    return codes

if __name__ == '__main__':
    c = walk()
    json.dump(c, open(DATA, 'w', newline='\n'), indent=0)
