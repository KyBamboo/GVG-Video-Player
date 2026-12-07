# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The pixel DC of inter-intra prediction: for many quantisers and neighbours, the block's pixel sum and the DC level
Windows' output implies (the levels L with (L s + 4) >> 3 equal to the output), and which rounding constants r in
(sum + r) // (8 s), or which forms, give such an L every time."""
import numpy as np
import w7p as P
import w7model as M

ref = P.Ref(6, 5, seed=1, kbit=40)
Y, U, V = (p.astype(int) for p in ref.planes)
cases = []
for q in range(1, 32):
    s = M.dc_scale(q)
    for mbx, mby in ((2, 2), (4, 1), (1, 3), (3, 3)):
        k = mby * 6 + mbx
        for bits, ld in (('0', 0), ('10', 1)):
            f = ref.one(k, '1000000' + '0' + bits + '1111' + '0000', q=q)
            if f is None:
                continue
            o = int(f[0][mby * 16, mbx * 16])
            y0, x0 = (mby * 16 - 8, mbx * 16) if ld else (mby * 16, mbx * 16 - 8)
            total = int(Y[y0:y0 + 8, x0:x0 + 8].sum())
            levels = [L for L in range(0, 300) if (L * s + 4) >> 3 == o]
            cases.append((q, s, total, levels))
print('%d cases' % len(cases))
forms = {}
for r in range(0, 200):
    forms['(sum + %d) // 8s' % r] = lambda t, s, r=r: (t + r) // (8 * s)
forms['(sum + 4s) // 8s'] = lambda t, s: (t + 4 * s) // (8 * s)
forms['(sum + 4s - 1) // 8s'] = lambda t, s: (t + 4 * s - 1) // (8 * s)
forms['((sum + 4) >> 3) // s'] = lambda t, s: ((t + 4) >> 3) // s
forms['((sum + 4) >> 3 + s/2) // s'] = lambda t, s: (((t + 4) >> 3) + (s >> 1)) // s
forms['((sum >> 3) + s/2) // s'] = lambda t, s: ((t >> 3) + (s >> 1)) // s
forms['(sum + (s >> 1)*8) // 8s'] = lambda t, s: (t + (s >> 1) * 8) // (8 * s)
forms['((sum + 32) >> 6) * 8 + s/2) // s'] = lambda t, s: ((((t + 32) >> 6) * 8) + (s >> 1)) // s
good = [name for name, fn in forms.items() if all(fn(t, s) in lv for q, s, t, lv in cases)]
print('forms that fit every case:', good)
for q, s, t, lv in cases[:0]:
    print(q, s, t, lv)
bad = {name: sum(fn(t, s) not in lv for q, s, t, lv in cases) for name, fn in forms.items() if not name.startswith('(sum + ') or name in good}
print('misses of the named forms:', {k: v for k, v in bad.items()})
