# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 at quantisers 1-5: block 0's final DC levels -60..60 (low-q table 0) read as the flat value Windows
gives, and simple dequantisations searched: D = sign(L) (a |L| - c) (any a, c), the block 128 + (D + 4) >> 3 for
|L| >= 2 (the flat path's for -1..1 with step m).

  python x8_lowq_dc.py
"""
import os, json
import x8w as W

W.setsize(32, 16)
LQ = json.load(open(os.path.join(W.L.DATA, 'x8_dc_lq_full.json')))
fin = {r[2]: r[0] for r in LQ['0'] if r[1] == 'final' and r[2] is not None and abs(r[2]) <= 60}
DATA = {}
for q in (1, 2, 3, 4, 5, 6, 7):
    vals = {}
    for lv, bits in sorted(fin.items()):
        f = W.frame('0' + '000' + bits, q)
        v = None if f is None else W.value(f, 0)
        vals[lv] = v if isinstance(v, int) else None
    DATA[q] = vals
    fits = []
    for a in range(1, 40):
        for c in range(-20, 21):
            ok = all(v is None or abs(L) <= 1 or v == min(255, max(0, 128 + ((((a * abs(L) - c) * (1 if L > 0 else -1)) + 4) >> 3)))
                     for L, v in vals.items())
            if ok:
                fits.append((a, c))
    small = {L: vals[L] for L in (-1, 0, 1)}
    print('q %d: D = sign(L)(a|L| - c) fits (a, c) %s; levels -1..1 give %s' % (q, fits[:6], small), flush=True)
json.dump({q: {str(k): v for k, v in d.items()} for q, d in DATA.items()}, open(os.path.join(W.L.DATA, 'x8_lowq_dc.json'), 'w'))
