# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walks the block pattern codes of interlaced frame P pictures through Windows' decoder: 2MVBP (2MVBPTAB 0-3) after a
mode code of two field vectors, 4MVBP (4MVBPTAB 0-3) after one of four vectors (frame or field). A string is the code
of the pattern whose vectors (and only those; the others predicted, here 0) show in the output.

The mode codes used: 2MV no coefficients '11' with 4MVSWITCH 0, MBMODETAB 0 (ifp_survey.py); four vectors as given.
A table is only kept when it comes out complete (Kraft sum 1, every pattern): that also checks the mode code.

  python ifp_bp.py 2 [TABLE ...]           writes data/ibp_codes.json ('2mv0'..)
  python ifp_bp.py 4 MODE KIND [TABLE ...]  KIND 4 (frame vectors) or 4f (field vectors)
"""
import json, os, sys, time
import numpy as np
import ifp as F, ifp_mode as Mo, ifp_mode2 as M2

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, 'data', 'ibp_codes.json')
MVS = [M2.A, M2.B, M2.C, M2.D]
# four vectors: any three of them (or of them and zeros) have a median of 0 each way, so a vector predicted from the
# others, or left out, is 0 whatever the rule
MVS4 = [(-8, 0), (0, 8), (8, 0), (0, -8)]

def pattern_of(m, b, n, kind, hdr):
    for pat in range(1 << n):
        want = [(MVS if n == 2 else MVS4)[k] if pat >> (n - 1 - k) & 1 else (0, 0) for k in range(n)]
        bits = m + b + ''.join(M2.mvb(v) for v in want if v != (0, 0))
        M2.HDR = hdr
        if M2.both(bits, lambda f: M2.residual_ok(f, M2.luma_pred(kind, want), 0)):
            return pat
    return None

def walk(m, n, kind, hdr, maxlen=10):
    codes = {}
    frontier = ['0', '1']
    while frontier:
        b = frontier.pop(0)
        p = pattern_of(m, b, n, kind, hdr)
        if p is not None:
            codes[b] = p
            continue
        if len(b) < maxlen:
            frontier += [b + '0', b + '1']
    k = sum(2.0 ** -len(c) for c in codes)
    return codes, k

if __name__ == '__main__':
    a = sys.argv[1:]
    data = json.load(open(OUT)) if os.path.exists(OUT) else {}
    if a[0] == '2':
        tabs = [int(x) for x in a[1:]] or [0, 1, 2, 3]
        for t in tabs:
            codes, k = walk('11', 2, 'field', dict(four=0, mbmodetab=0, bp2tab=t))
            print('2MVBP table %d: %s, kraft %.4f, %d patterns' % (t, codes, k, len(set(codes.values()))), flush=True)
            if k == 1 and len(set(codes.values())) == len(codes):
                data['2mv%d' % t] = codes
    else:
        m, kind = a[1], a[2]
        tabs = [int(x) for x in a[3:]] or [0, 1, 2, 3]
        for t in tabs:
            t0 = time.time()
            codes, k = walk(m, 4, kind, dict(four=1, mbmodetab=0, bp4tab=t))
            print('4MVBP table %d (mode %s, %s): %d codes, %d patterns, kraft %.4f, %.0f s' % (t, m, kind, len(codes), len(set(codes.values())), k, time.time() - t0), flush=True)
            if k == 1 and len(set(codes.values())) == len(codes) == 16:
                data['4mv%d' % t] = codes
    json.dump(data, open(OUT, 'w'), indent=0)
