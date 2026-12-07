# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""aic_fit.py for each plane: one intra macroblock among skipped ones (DC differences 0, no AC), direction codes
for left and top, many quantisers and places; which rounding forms of the neighbour's pixel sum give the DC level
Windows' output implies, per plane."""
import numpy as np
import w7p as P
import w7model as M

ref = P.Ref(6, 5, seed=1, kbit=40)
planes = [p.astype(int) for p in ref.planes]
cases = {0: [], 1: [], 2: []}
for q in range(1, 32):
    s = M.dc_scale(q)
    for mbx, mby in ((2, 2), (4, 1), (1, 3), (3, 3), (5, 4), (1, 1)):
        k = mby * 6 + mbx
        # codes: '0' luma left chroma left, '111' luma top chroma top
        for bits, top in (('0', 0), ('111', 1)):
            f = ref.one(k, '1000000' + '0' + bits + '1111' + '0000', q=q)
            if f is None:
                continue
            for pl in range(3):
                n = 16 if pl == 0 else 8
                o = int(f[pl][mby * n, mbx * n])
                y0, x0 = (mby * n - 8, mbx * n) if top else (mby * n, mbx * n - 8)
                total = int(planes[pl][y0:y0 + 8, x0:x0 + 8].sum())
                levels = [L for L in range(0, 300) if (L * s + 4) >> 3 == o]
                cases[pl].append((q, s, total, levels))
forms = {
    '((sum + 4) >> 3) // s': lambda t, s: ((t + 4) >> 3) // s,
    '(sum >> 3) // s': lambda t, s: (t >> 3) // s,
    '(sum + 4s) // 8s': lambda t, s: (t + 4 * s) // (8 * s),
    '(((sum + 4) >> 3) + s/2) // s': lambda t, s: (((t + 4) >> 3) + (s >> 1)) // s,
    '((sum >> 3) + s/2) // s': lambda t, s: ((t >> 3) + (s >> 1)) // s,
    '(sum + 32) >> 6 scaled': lambda t, s: (((t + 32) >> 6) * 8) // s,
    '((sum + 32) >> 6) * 8 + s/2) // s': lambda t, s: ((((t + 32) >> 6) * 8) + (s >> 1)) // s,
    '((sum + 4) >> 3) * 1 // s + round': lambda t, s: round(((t + 4) >> 3) / s),
}
for pl in range(3):
    print('plane %d: %d cases' % (pl, len(cases[pl])))
    for name, fn in forms.items():
        miss = [(q, s, t, lv) for q, s, t, lv in cases[pl] if fn(t, s) not in lv]
        print('  %-36s %3d misses %s' % (name, len(miss), miss[:3]))
