# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Which pixels the loop filter changes in an interlaced frame P picture: one macroblock with no vector, block 0 only
coded, the transform type for the whole picture (8x4, 4x8 or 4x4), coefficients in chosen parts; Windows' output with
LOOPFILTER 1 against GVG's with the filter off (vt_lf_pq 99), over ifp.py's textured reference.

  python lf_ifp2.py
"""
import json, os
import numpy as np
import ifp as F, ilab as I, inter_scan as S, compare_frames as C, wmvlib as W

HERE = os.path.dirname(os.path.abspath(__file__))
SEED = 101
P = I.priv(F.W_, F.H_, vstx=1, loop=1)
MODES = {v: k for k, v in json.load(open(os.path.join(HERE, 'data', 'imbmode_codes.json')))['00'].items()}
Q = {v: k for k, v in json.load(open(os.path.join(HERE, 'data', 'icbp_codes.json')))['0'].items()}
TT = json.load(open(os.path.join(HERE, 'data', 'tt_codes.json')))['5']
SUB = {v: k for k, v in TT['subblk'].items()}

def ref_unit():
    import ifuzz
    g = ifuzz.IGen(F.W_, F.H_, SEED, field=0)
    g.pq_fixed = 4
    return I.unit(g.i_frame())

REF = ref_unit()

def picture(mode, ttfrm, parts, level=6):
    hdr = F.p_header(pq=5, ac='1' + I.ub(ttfrm, 2) + '0')
    k = F.MY * F.MBW + F.MX
    body = ''
    if ttfrm in (1, 2):
        sel = {3: '0', 2: '11', 1: '10'}[parts]
        body = sel + ''.join(S.esc(0, level) for _ in range(bin(parts).count('1')))
    else:
        body = SUB[parts] + ''.join(S.esc(0, level) for _ in range(bin(parts).count('1')))
    s = hdr + '1' * k + '0' + MODES[mode] + Q[32] + body + '1' * (F.MBW * F.MBH - k - 1)
    return [REF, I.unit(s)]

def changed(mode, ttfrm, parts):
    units = picture(mode, ttfrm, parts)
    a, _, _, _ = W.decode('WVC1', F.W_, F.H_, P, units)
    C.ours('WVC1', F.W_, F.H_, P, units[:0])
    C._t.vt_lf_pq(99)
    C._t.vt_probe(1)
    b, _ = C.ours('WVC1', F.W_, F.H_, P, units)
    C._t.vt_lf_pq(0)
    if len(a) < 2 or len(b) < 2:
        return None
    d = a[1][0].astype(int) - b[1][0].astype(int)
    y0, x0 = F.MY * 16, F.MX * 16
    win = d[y0 - 4:y0 + 20, x0 - 4:x0 + 20]
    ys, xs = np.nonzero(win)
    return sorted(set((ys - 4).tolist())), sorted(set((xs - 4).tolist())), int((a[1][1] != b[1][1]).sum())

if __name__ == '__main__':
    for mode in ('1mv0+cbp frame', '1mv0+cbp field'):
        for ttfrm, name in ((1, '8x4'), (2, '4x8'), (3, '4x4')):
            for parts in ((3, 2, 1) if ttfrm < 3 else (15, 8, 4, 2, 1, 9, 6)):
                r = changed(mode, ttfrm, parts)
                print('%-15s %s parts %2d: lines changed %s, columns %s, chroma %s' % (mode, name, parts, *(r or ('?', '?', '?'))), flush=True)
