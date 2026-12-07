# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 7's inter scan: an inter macroblock (vector 0) with block 0 alone coded holds a run-0 level-1 code that doesn't
end the block k times, then one that does (chroma intra table 0, which inter blocks use): each repeat one more
coefficient, read from the output minus the reference by fitting the cosine basis. Also the luma inter table check:
the same with table 1 and 2.

  python inter_scan.py      adds 'inter' to data/scans.json
"""
import json, os
import numpy as np
import w8lib as L, w7model as M
import w7p as P
import ac_codes as A

MBP = {tuple(v): c for c, v in json.load(open(os.path.join(L.DATA, 'mb_p_codes.json'))).items()}
MV = json.load(open(os.path.join(L.DATA, 'mv_codes.json')))
MV0 = next(c for c, v in MV['0']['codes'].items() if v == [0, 0])
Q = 6
QMUL, QADD = 2 * Q, (Q - 1) | 1


def read(d):
    est = A.A @ d.astype(float) @ A.A.T
    return {(v, u) for v in range(8) for u in range(8) if abs(est[v, u]) > QADD + 0.4 * QMUL}


def measure(rl):
    codes = M.ACJ['intra_chroma%d' % rl]['codes']
    more = min((c for c, e in codes.items() if e[0] == 0 and e[2] == 1 and e[1] == [1, 0]), key=len)
    end = min((c for c, e in codes.items() if e[0] == 1 and e[2] == 1 and e[1] == [1, 0]), key=len)
    ref = P.Ref(3, 3, seed=1, kbit=300)
    k = 4
    scan, prev = [], set()
    for n in range(0, 64):
        f = ref.one(k, MBP[(0, 0b100000)] + MV0 + (more + '0') * n + end + '0', q=Q, rl=rl)
        if f is None:
            print('  broken at %d repeats' % n)
            break
        d = f[0][16:24, 16:24].astype(int) - ref.planes[0][16:24, 16:24]
        pos = read(d)
        new = pos - prev
        if len(new) != 1:
            print('  %d repeats: %d new %s' % (n, len(new), sorted(new)))
            break
        scan.append(new.pop())
        prev = pos
    return scan


scans = json.load(open(os.path.join(L.DATA, 'scans.json')))
for rl in (0, 1, 2):
    s = measure(rl)
    print('table %d: %d positions: %s' % (rl, len(s), ' '.join('%d%d' % p for p in s)))
    if rl == 0:
        scans['inter'] = [list(p) for p in s]
json.dump(scans, open(os.path.join(L.DATA, 'scans.json'), 'w'))
