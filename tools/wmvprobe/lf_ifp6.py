# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The edges inside a 4x4 transform in interlaced frame P pictures, measured: over ifp.py's flat-block reference, one
macroblock (no vector) with one block coded as 4x4 (TTFRM 4x4) and one sub-block of it holding a small DC, so its
edges inside the block are small steps the filter acts on. Windows' output (LOOPFILTER 1) against GVG's unfiltered:
which halves of the block's horizontal inner edge (left, right) and vertical one (top, bottom) Windows changed.

  python lf_ifp6.py
"""
import json, os
import numpy as np
import ifp as F, ilab as I, wmvlib as W, compare_frames as C, cbp_codes as CB, vc1tables as T

HERE = os.path.dirname(os.path.abspath(__file__))
P = I.priv(F.W_, F.H_, vstx=1, loop=1)
REF = I.unit(F.ref_bits(1))
MODES = {v: k for k, v in json.load(open(os.path.join(HERE, 'data', 'imbmode_codes.json')))['00'].items()}
Q = {v: k for k, v in json.load(open(os.path.join(HERE, 'data', 'icbp_codes.json')))['0'].items()}
PQI = 12  # PQUANT 9
TT = json.load(open(os.path.join(HERE, 'data', 'tt_codes.json')))['5']
SUB = {v: k for k, v in TT['subblk'].items()}
sc = json.load(open(os.path.join(HERE, 'data', 'scans.json')))
POS0 = tuple(T.scan_from(sc['normal'], tuple(sc['normal_first']))[1])
DC1 = CB.code_of('lm_inter', 1, POS0, 1) + '0'   # (PQINDEX above 8: the low motion table)

def run(mode, block, sub):
    hdr = F.p_header(pq=PQI, ac='1' + I.ub(3, 2) + '0')
    k = F.MY * F.MBW + F.MX
    s = hdr + '1' * k + '0' + MODES[mode] + Q[1 << (5 - block)] + SUB[sub] + DC1 + '1' * (F.MBW * F.MBH - k - 1)
    units = [REF, I.unit(s)]
    a = W.decode('WVC1', F.W_, F.H_, P, units)[0]
    C.ours('WVC1', F.W_, F.H_, P, units[:0])
    C._t.vt_lf_pq(99)
    C._t.vt_probe(1)
    b = C.ours('WVC1', F.W_, F.H_, P, units)[0]
    C._t.vt_lf_pq(0)
    plane = 0 if block < 4 else block - 3
    n = 16 if plane == 0 else 8
    d = a[1][plane][F.MY * n:F.MY * n + n, F.MX * n:F.MX * n + n].astype(int) != b[1][plane][F.MY * n:F.MY * n + n, F.MX * n:F.MX * n + n].astype(int)
    return d

def halves(d, block, field):
    col, row = (block & 1, block >> 1) if block < 4 else (0, 0)
    x0 = col * 8
    if block < 4 and field:
        hl = [row + 6, row + 8]                       # field row 3 | 4 of the field block
        vt = list(range(row, row + 8, 2)); vb = list(range(row + 8, 16, 2))
    else:
        y0 = row * 8
        hl = [y0 + 2, y0 + 3, y0 + 4, y0 + 5]        # rows 2 | 4 and 3 | 5 (by fields)
        vt = list(range(y0, y0 + 4)); vb = list(range(y0 + 4, y0 + 8))
    out = []
    out.append('L' if d[np.ix_(hl, range(x0, x0 + 4))].any() else '-')
    out.append('R' if d[np.ix_(hl, range(x0 + 4, x0 + 8))].any() else '-')
    out.append('T' if d[np.ix_(vt, [x0 + 3, x0 + 4])].any() else '-')
    out.append('B' if d[np.ix_(vb, [x0 + 3, x0 + 4])].any() else '-')
    return ''.join(out)

if __name__ == '__main__':
    names = {8: 'top left', 4: 'top right', 2: 'bottom left', 1: 'bottom right'}
    for mode, field in (('1mv0+cbp frame', 0), ('1mv0+cbp field', 1)):
        for block in (0, 1, 2, 3, 4):
            row = []
            for sub in (8, 4, 2, 1):
                row.append('%s: %s' % (names[sub], halves(run(mode, block, sub), block, field)))
            print('%-15s block %d  %s' % (mode, block, ' | '.join(row)), flush=True)
