# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Inter-intra prediction, one intra macroblock among skipped ones (all DC differences 0, no AC), each direction
code: Windows' value per block against the rule's (block 0 and chroma from the neighbouring block's pixels, as
(sum + 4 s) // (8 s); blocks 1 and 2 from block 0; block 3 by the gradients), at a few quantisers."""
import numpy as np
import w7p as P
import w7model as M

ref = P.Ref(6, 5, seed=1, kbit=40)
Y, U, V = (p.astype(int) for p in ref.planes)
for q in (4, 9, 20):
    s = M.dc_scale(q)
    pdc = lambda p, y, x: (int(p[y:y + 8, x:x + 8].sum()) + 4 * s) // (8 * s)
    out = lambda lv: (lv * s + 4) >> 3
    for mbx, mby in ((2, 2), (0, 2), (3, 0)):
        k = mby * 6 + mbx
        for code, bits in enumerate(('0', '10', '110', '111')):
            ld, cd = (0, 1, 0, 1)[code], (0, 0, 1, 1)[code]
            p0 = M.dc_pred0(q)
            if ld:
                b0 = pdc(Y, mby * 16 - 8, mbx * 16) if mby else p0
            else:
                b0 = pdc(Y, mby * 16, mbx * 16 - 8) if mbx else p0
            cu = (pdc(U, mby * 8 - 8, mbx * 8) if mby else p0) if cd else (pdc(U, mby * 8, mbx * 8 - 8) if mbx else p0)
            cv = (pdc(V, mby * 8 - 8, mbx * 8) if mby else p0) if cd else (pdc(V, mby * 8, mbx * 8 - 8) if mbx else p0)
            f = ref.one(k, '1000000' + '0' + bits + '1111' + '0000', q=q)
            if f is None:
                print('q %d mb (%d,%d) code %s: broken' % (q, mbx, mby, bits))
                continue
            got = [int(f[0][mby * 16 + (i >> 1) * 8, mbx * 16 + (i & 1) * 8]) for i in range(4)]
            got += [int(f[1][mby * 8, mbx * 8]), int(f[2][mby * 8, mbx * 8])]
            want = [out(b0)] * 4 + [out(cu), out(cv)]
            print('q %2d mb (%d,%d) code %-3s: Windows %s  rule %s %s' % (q, mbx, mby, bits, got, want, 'ok' if got == want else ''))
