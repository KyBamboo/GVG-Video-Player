# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The scan orders of inter blocks in Advanced profile, measured as inter_scan.py does for Main profile, on hand-built
frames behind the sequence header and entry point of Windows' encoder.

  python inter_scan_adv.py        writes data/scans_inter_adv.json
"""
import json, os, sys
import numpy as np
import wmvlib as W, wmvlab as L, inter_scan as I, mv_codes as V

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, 'data', 'scans_inter_adv.json')
FR = W.ramp(96, 96, 2)
_u, _k, _t, PRIV0 = W.encode('WVC1', FR, 96, 96, kbps=1000)
_at = PRIV0.index(bytes([0, 0, 1, 14])) + 4
PRIV = PRIV0[:_at] + bytes([PRIV0[_at] & ~8]) + PRIV0[_at + 1:]  # no loop filter
PQ = 5
ZL, ZC = V.LUMA[0], V.CHROMA[0]

def escape(b):
    """Emulation prevention: 00 00 is never followed by a byte up to 03 as such."""
    out = bytearray()
    zeros = 0
    for x in b:
        if zeros >= 2 and x <= 3:
            out.append(3)
            zeros = 0
        out.append(x)
        zeros = zeros + 1 if x == 0 else 0
    return bytes(out)

def i_frame():
    """Flat: nothing coded, no differences."""
    s = '110' + '00' + '0' + L.ub(PQ, 5) + '0' + '0' + '010' + '0' * V.MBH + '0' + '0' + '0'
    for _ in range(V.MBW * V.MBH):
        s += '1' + ZL * 4 + ZC * 2
    return escape(L.to_bytes(s))

FLAT = i_frame()
REF = L.decode.__wrapped__ if False else None
_a = W.decode('WVC1', 96, 96, PRIV, [FLAT])
REFY = _a[0][0][0].astype(int)

def hdr(ttfrm):
    return '0' + '00' + '0' + L.ub(PQ, 5) + '0' + '0' + '0000' + '0' + '0000' + L.ub(0, 2) + L.ub(0, 2) + '1' + L.ub(ttfrm, 2) + '0' + '0'

def frame(ttfrm, sub, run, level):
    s = hdr(ttfrm) + '1' * I.K + '0' + '010' + I.CODE[32] + sub + I.esc(run, level) + '1' * (V.MBW * V.MBH - I.K - 1)
    fr = W.decode('WVC1', 96, 96, PRIV, [FLAT, escape(L.to_bytes(s))])[0]
    if len(fr) < 2 or (fr[1][0].max() == 0 and fr[1][1].max() == 0):
        return None
    y0, x0 = V.MY * 16, V.MX * 16
    return fr[1][0][y0:y0 + 8, x0:x0 + 8].astype(int) - REFY[y0:y0 + 8, x0:x0 + 8]

def measure(name, level=20):
    ttfrm, sub, w, h, (oy, ox) = I.SHAPES[name]
    scan, misses = [], 0
    for run in range(w * h):
        d = frame(ttfrm, sub, run, level)
        if d is None:
            print(name, 'run', run, 'broken')
            break
        block = d[oy:oy + h, ox:ox + w]
        value = level * 2 * PQ
        hits = [(u, v) for v in range(h) for u in range(w) if np.array_equal(I.model(w, h, u, v, value), block)]
        if len(hits) != 1:
            near = min(((np.abs(I.model(w, h, u, v, value) - block).sum(), u, v) for v in range(h) for u in range(w)))
            print(name, 'run', run, 'exact', hits, 'nearest', near)
            misses += 1
            scan.append((near[1], near[2]))
        else:
            scan.append(hits[0])
    print(name, len(scan), 'positions,', len(set(scan)), 'distinct,', misses, 'not exact')
    return scan

if __name__ == '__main__':
    main = json.load(open(I.DATA))
    out = {}
    for name in I.SHAPES:
        out[name] = measure(name)
    json.dump(out, open(DATA, 'w', newline='\n'), indent=0)
    for n in ('8x8', '8x4_top', '4x8_left', '4x4_0'):
        print(n, 'same as Main' if [tuple(x) for x in main[n]] == out[n] else out[n])
    print('same 8x4:', out['8x4_top'] == out['8x4_bottom'], '4x8:', out['4x8_left'] == out['4x8_right'],
          '4x4:', all(out['4x4_%d' % i] == out['4x4_0'] for i in range(4)))
