# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The block Windows gives for two strings of intra luma table 2's open branch, against the reconstruction from one
coefficient at (0,1) of the read level, and with (1,0) level 1 added."""
import numpy as np
import ac_codes as A

t = A.Table(2)
np.set_printoptions(linewidth=160)
for P in ('0000000001000', '0000000001001'):
    f = t.frame(P)
    b = f[0][:8, :8].astype(int)
    print(P, 'Windows:')
    print(b)
    for extra in (False, True):
        c = np.zeros((8, 8))
        c[0, 1] = (A.QMUL * 7 + A.QADD) * (1 if P.endswith('0') else -1)
        if extra:
            c[1, 0] = A.QMUL + A.QADD
        rec = np.clip(np.round(A.idct(c) + 128), 0, 255).astype(int)
        print('  model %s: max difference %d' % ('(0,1) +(1,0)' if extra else '(0,1) alone', np.abs(rec - b).max()))
        print(rec - b)
