# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The scan orders of inter blocks of each transform size in interlaced frame P pictures, measured as inter_scan_adv.py
does for progressive ones: the transform type for the whole picture (TTMBF 1, TTFRM), one macroblock with no vector
(mode 1mv0+cbp frame) and only block 0 coded, holding one coefficient by the escape at each run in turn; where it
lands is the scan's next position.

  python iscan_tt.py       writes data/scans_inter_interlaced.json
"""
import json, os
import numpy as np
import ifp as F, ilab as I, inter_scan as S

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, 'data', 'scans_inter_interlaced.json')
P = I.priv(F.W_, F.H_, vstx=1)
REF_U = I.unit(F.ref_bits(1))
REFY = I.decode(P, [REF_U], F.W_, F.H_)[0][0][0].astype(int)
MODE = {v: k for k, v in json.load(open(os.path.join(HERE, 'data', 'imbmode_codes.json')))['00'].items()}['1mv0+cbp frame']
Q32 = {v: k for k, v in json.load(open(os.path.join(HERE, 'data', 'icbp_codes.json')))['0'].items()}[32]
PQ = 5

def frame(ttfrm, sub, run, level):
    hdr = F.p_header(pq=PQ, ac='1' + I.ub(ttfrm, 2) + '0')
    k = F.MY * F.MBW + F.MX
    s = hdr + '1' * k + '0' + MODE + Q32 + sub + S.esc(run, level) + '1' * (F.MBW * F.MBH - k - 1)
    fr = I.decode(P, [REF_U, I.unit(s)], F.W_, F.H_)[0]
    if len(fr) < 2 or F.broken(fr[1]):
        return None
    y0, x0 = F.MY * 16, F.MX * 16
    return fr[1][0][y0:y0 + 8, x0:x0 + 8].astype(int) - REFY[y0:y0 + 8, x0:x0 + 8]

def measure(name, level=20):
    ttfrm, sub, w, h, (oy, ox) = S.SHAPES[name]
    scan = []
    for run in range(w * h):
        d = frame(ttfrm, sub, run, level)
        if d is None:
            print(name, 'run', run, 'broken')
            break
        block = d[oy:oy + h, ox:ox + w]
        hits = [(u, v) for v in range(h) for u in range(w) if np.array_equal(S.model(w, h, u, v, level * 2 * PQ), block)]
        if len(hits) != 1:
            print(name, 'run', run, 'no single position', hits)
            break
        scan.append(hits[0])
    return scan

if __name__ == '__main__':
    adv = json.load(open(os.path.join(HERE, 'data', 'scans_inter_adv.json')))
    out = {}
    for name in S.SHAPES:
        out[name] = measure(name)
        print('%-11s %2d positions: %s' % (name, len(out[name]), 'same as progressive Advanced' if out[name] == [tuple(x) for x in adv[name]] else out[name]), flush=True)
    json.dump(out, open(OUT, 'w', newline='\n'), indent=0)
