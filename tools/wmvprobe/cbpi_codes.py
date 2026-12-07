# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walks the four inter coded block pattern codes through Windows' decoder: a hand-built P frame's central macroblock,
a zero vector with coefficients, then the string under test; each of the 64 patterns is tried, every block in it one
coefficient (a known code ending the block). The pattern the output shows is the string's.

  python cbpi_codes.py [VECTOR_CODE]     writes data/cbp_inter.json
"""
import json, os, sys, time
import numpy as np
import wmvlib as W, wmvlab as L, ac_codes as A
import mv_codes as V

HERE = os.path.dirname(os.path.abspath(__file__))
AC = json.load(open(A.DATA))
T = next(c for c, e in AC['hr_inter']['codes'].items() if e[0] == 1 and e[2] == 1 and tuple(e[1]) == (1, 0))
K = V.MY * V.MBW + V.MX

def frame(mv, q, pattern, cbptab, pad='0'):
    s = V.p_header(0, cbptab) + '1' * K + '0' + mv + q
    for i in range(6):
        if pattern >> (5 - i) & 1:
            s += T + '0'
    s += '1' * (V.MBW * V.MBH - K - 1)
    fr, fails = L.decode(V.PRIV, [V.REF_UNIT, L.to_bytes(s, pad)], V.W_, V.H_)
    return fr[1] if len(fr) > 1 else None

def block_ranges():
    y0, x0 = V.MY * 16, V.MX * 16
    return [(0, y0, x0, 8), (0, y0, x0 + 8, 8), (0, y0 + 8, x0, 8), (0, y0 + 8, x0 + 8, 8), (1, y0 // 2, x0 // 2, 8), (2, y0 // 2, x0 // 2, 8)]

def shows(f, pattern):
    """The frame equals the reference but for the pattern's blocks, each of them changed."""
    if f is None:
        return False
    diff = [np.array(f[c], dtype=int) - np.array(V.REF[c], dtype=int) for c in range(3)]
    for i, (c, y, x, n) in enumerate(block_ranges()):
        d = diff[c][y:y + n, x:x + n]
        if bool(pattern >> (5 - i) & 1) != bool(d.any()):
            return False
        diff[c][y:y + n, x:x + n] = 0
    return not any(d.any() for d in diff)

def walk(mv, cbptab):
    t0 = time.time()
    codes, tests = {}, 0
    frontier = ['0', '1']
    while frontier:
        P = frontier.pop(0)
        hit = None
        for pattern in range(64):
            tests += 1
            if shows(frame(mv, P, pattern, cbptab), pattern) and shows(frame(mv, P, pattern, cbptab, '1'), pattern):
                hit = pattern
                break
        if hit is not None:
            codes[P] = hit
            continue
        if len(P) < max([12] + [len(c) for c in codes]) + 2:
            frontier += [P + '0', P + '1']
    print('vector %s, table %d: %d codes (%d distinct), longest %d, kraft %.6f, %d tests, %.0f s' % (
        mv, cbptab, len(codes), len(set(codes.values())), max(map(len, codes), default=0), sum(2.0 ** -len(c) for c in codes),
        tests, time.time() - t0), flush=True)
    return codes

if __name__ == '__main__':
    mv = sys.argv[1] if len(sys.argv) > 1 else '010'
    out = {}
    for t in range(4):
        out[str(t)] = walk(mv, t)
        json.dump(out, open(os.path.join(HERE, 'data', 'cbp_inter.json'), 'w'), indent=0)
