# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The edge inside a split transform in interlaced frame P pictures: one macroblock (no vector) whose block is split
in two (8x4 or 4x8, the type for the whole picture) with both halves coded at different DC levels, so the halves meet
at an edge; Windows' output (LOOPFILTER 1) against GVG's (which leaves such edges): the pixels Windows changes.

  python lf_ifp4.py
"""
import json, os
import numpy as np
import ifp as F, ilab as I, wmvlib as W, compare_frames as C, cbp_codes as CB, vc1tables as T
import lf_ifp2 as L2

HERE = os.path.dirname(os.path.abspath(__file__))
sc = json.load(open(os.path.join(HERE, 'data', 'scans.json')))
POS0 = tuple(T.scan_from(sc['normal'], tuple(sc['normal_first']))[1])
LV = {lv: CB.code_of('hr_inter', 1, POS0, lv) for lv in (1, 2, 3, 4)}

def go(mode, ttfrm, block, levels):
    hdr = F.p_header(pq=5, ac='1' + I.ub(ttfrm, 2) + '0')
    k = F.MY * F.MBW + F.MX
    pat = 1 << (5 - block)
    body = '0' + LV[levels[0]] + '0' + LV[levels[1]] + '0'
    s = hdr + '1' * k + '0' + L2.MODES[mode] + L2.Q[pat] + body + '1' * (F.MBW * F.MBH - k - 1)
    units = [L2.REF, I.unit(s)]
    a = W.decode('WVC1', F.W_, F.H_, L2.P, units)[0]
    b = C.ours('WVC1', F.W_, F.H_, L2.P, units)[0]
    plane = 0 if block < 4 else block - 3
    d = a[1][plane].astype(int) - b[1][plane].astype(int)
    n = 16 if plane == 0 else 8
    y0, x0 = F.MY * n, F.MX * n
    pts = sorted(set((int(y) - y0, int(x) - x0) for y, x in zip(*np.nonzero(d))))
    return pts

if __name__ == '__main__':
    for mode in ('1mv0+cbp frame', '1mv0+cbp field'):
        for ttfrm, name in ((1, '8x4'), (2, '4x8')):
            for block in (0, 3, 4):
                pts = go(mode, ttfrm, block, (1, 4))
                lines = sorted(set(p[0] for p in pts))
                cols = sorted(set(p[1] for p in pts))
                print('%-15s %s block %d: %2d pixels; lines %s cols %s' % (mode, name, block, len(pts), lines, cols), flush=True)
