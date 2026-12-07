# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Interlaced frame I pictures, AC prediction on, blocks at the picture's edge: which scan Windows uses (the measuring of
iscan.py), and whether it predicts. The macroblock under test at (0, 0), (1, 0) or (0, 1) of a 32 x 32 picture.

  python iscan_edge.py
"""
import json, os
import iscan as S, ilab as I, vc1tables as T, ac_codes as A

def frame_at(pos, mb, pq=3):
    order = [(0, 0), (1, 0), (0, 1), (1, 1)]
    s = I.frame_head('I') + I.pq_bits(pq) + '00000' + '00000' + '10' + '10' + '0'
    for p in order:
        s += mb if p == pos else S.ZMB
    f, fails = I.decode(S.P, [I.unit(s)], 32, 32)
    return f[0] if f else None

def block_px(f, pos, i):
    y, u, v = f
    x0, y0 = pos[0], pos[1]
    if i >= 4:
        return (u, v)[i - 4][y0 * 8:y0 * 8 + 8, x0 * 8:x0 * 8 + 8]
    mb = y[y0 * 16:y0 * 16 + 16, x0 * 16:x0 * 16 + 16]
    return mb[(i >> 1) * 8:(i >> 1) * 8 + 8, (i & 1) * 8:(i & 1) * 8 + 8]

def measure(pos, block):
    prefix = S.INV[1 << (5 - block)]
    reader = S.Reader(3, True, [0])
    run0, end = (S.RUN0, S.CB.TY) if block < 4 else S.chroma_codes()
    def read(ac):
        s = '0' + prefix + '1'
        for i in range(6):
            s += I.ZL if i < 4 else I.ZC
            if i == block:
                s += ac
        f = frame_at(pos, s)
        if f is None or I.zero(f):
            return None
        return reader.read(block_px(f, pos, block))
    first = read(end + '0')
    steps, prev = [], set()
    for k in range(1, 63):
        r = read((run0 + '0') * k + end + '0')
        if not r:
            break
        steps.append([p for p in r if p not in prev])
        prev = set(r)
    return T.scan_from(steps, tuple(list(first)[0])) if first else None

if __name__ == '__main__':
    sc = json.load(open(os.path.join(S.CB.HERE, 'data', 'scans.json')))
    known = {n: T.scan_from(sc[n], tuple(sc[n + '_first'])) for n in ('normal', 'left', 'top')}
    known['interlaced'] = [tuple(p) for p in json.load(open(os.path.join(S.CB.HERE, 'data', 'scans_interlaced_i.json')))['normal_frame']]
    for pos, block, what in (((0, 0), 0, 'no neighbours'), ((0, 0), 4, 'chroma, no neighbours'), ((1, 0), 0, 'top row, left neighbour'),
                             ((1, 0), 4, 'chroma, top row'), ((0, 1), 0, 'left column, top neighbour'), ((0, 1), 4, 'chroma, left column'),
                             ((0, 0), 1, 'top row, left in the MB'), ((0, 0), 2, 'left column, top in the MB')):
        order = measure(pos, block)
        name = [n for n, o in known.items() if o == order]
        print('MB %s block %d (%s): %s' % (pos, block, what, name[0] if name else order), flush=True)
