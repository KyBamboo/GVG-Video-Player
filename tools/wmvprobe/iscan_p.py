# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Scan orders inside interlaced frame P pictures, measured as iscan.py does: an inter macroblock with no vector (mode
1mv0+cbp, by frame or by fields) and only block 0 coded, its residual read back against the reference; and an intra
macroblock (AC prediction off). A run-0 code that doesn't end the block, repeated, fills each next position.

  python iscan_p.py      prints the orders against the known ones; writes data/scans_interlaced_p.json
"""
import json, os
import numpy as np
import ifp as F, ifp_mode as Mo, ifp_cbp as CP, iscan as S, vc1tables as T, cbp_codes as CB, vc1model as VM, ac_codes as A

HERE = os.path.dirname(os.path.abspath(__file__))
MODES = json.load(open(os.path.join(HERE, 'data', 'imbmode_codes.json')))['00']
M = {v: k for k, v in MODES.items()}
Q = {v: k for k, v in json.load(open(os.path.join(HERE, 'data', 'icbp_codes.json')))['0'].items()}
sc = json.load(open(os.path.join(HERE, 'data', 'scans.json')))
POS0 = tuple(T.scan_from(sc['normal'], tuple(sc['normal_first']))[1])
INTER0 = CB.code_of('hr_inter', 0, POS0, 1) + '0'
INTER_END = CB.code_of('hr_inter', 1, POS0, 1) + '0'
INTRA0 = CB.code_of('hr_intra', 0, POS0, 1) + '0'
INTRA_END = CB.code_of('hr_intra', 1, POS0, 1) + '0'
TINV = np.linalg.inv(VM.T8.astype(float))
SCALE = 10  # PQINDEX 5: uniform, 2 * 5

def read(res):
    """Coefficient positions and levels of a residual block (exact against the transform), or None."""
    est = 1024.0 * TINV.T @ res.astype(float) @ TINV
    c = np.zeros((8, 8), np.int64)
    out = {}
    for v in range(8):
        for u in range(8):
            lv = int(round(est[v, u] / SCALE))
            if lv:
                c[v, u] = lv * SCALE
                out[(v, u)] = lv
    return out if out and np.array_equal(VM.idct8(c), res) else None

def block0(f, field, base):
    y = F.mb_of(f, Mo.LX, Mo.LY) - base
    return y[0::2, :8] if field else y[:8, :8]

def measure(kind, field):
    ref = F.setup()[2][0].astype(np.int64)[Mo.LY * 16:Mo.LY * 16 + 16, Mo.LX * 16:Mo.LX * 16 + 16]
    if kind == 'inter':
        mode = M['1mv0+cbp field' if field else '1mv0+cbp frame']
        head, run0, end, base = mode + Q[32], INTER0, INTER_END, ref
    else:
        head, run0, end, base = M['intra'] + str(field) + '1' + Q[32] + '0', INTRA0, INTRA_END, 128
    def go(ac):
        tail = ac + (S.I.ZL * 3 + S.I.ZC * 2 if kind == 'intra' else '')
        f = Mo.last(head + (S.I.ZL if kind == 'intra' else '') + tail, four=0, mbmodetab=0)
        if F.broken(f):
            return None
        return read(block0(f, field, base))
    first = go(end)
    steps, prev = [], set()
    for k in range(1, 63):
        r = go(run0 * k + end)
        if not r:
            break
        steps.append([p for p in r if p not in prev])
        prev = set(r)
    return T.scan_from(steps, tuple(list(first)[0])) if first else None

if __name__ == '__main__':
    known = {'progressive intra': T.scan_from(sc['normal'], tuple(sc['normal_first'])),
             'interlaced intra': [tuple(p) for p in json.load(open(os.path.join(HERE, 'data', 'scans_interlaced_i.json')))['normal_frame']]}
    si = json.load(open(os.path.join(HERE, 'data', 'scans_inter.json')))
    known['progressive inter 8x8'] = [(v, u) for u, v in si['8x8']]
    out = {}
    for kind in ('inter', 'intra'):
        for field in (0, 1):
            order = measure(kind, field)
            name = '%s_%s' % (kind, 'field' if field else 'frame')
            if order:
                out[name] = [list(p) for p in order]
            same = [n for n, o in known.items() if o == order]
            print('%-12s %2s positions: %s' % (name, len(order) if order else 0, same[0] if same else order), flush=True)
    json.dump(out, open(os.path.join(HERE, 'data', 'scans_interlaced_p.json'), 'w'), indent=0)
