# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""What Windows makes of strings in intra luma table 2's open branch (000000000...): broken or not, and the block's
rough coefficients (largest few by the cosine fit), with each sign bit and with a code ending the block after."""
import itertools, sys
import numpy as np
import ac_codes as A

t = A.Table(2)
TERM = '0111'
for n in range(1, 7):
    for bb in itertools.product('01', repeat=n):
        P = '000000000' + ''.join(bb)
        rows = []
        for tail in ('0', '1', '0' + TERM + '0'):
            f = t.frame(P + tail)
            if f is None:
                rows.append('broken')
                continue
            d = (f[0][:8, :8].astype(int) - 128).astype(float)
            est = A.A @ d @ A.A.T
            top = sorted(((abs(est[v, u]), v, u, est[v, u]) for v in range(8) for u in range(8) if u or v), reverse=True)[:2]
            rows.append('range %d..%d %s' % (f[0][:8, :8].min(), f[0][:8, :8].max(),
                                              ' '.join('(%d,%d)=%.0f' % (v, u, e) for _, v, u, e in top)))
        if any(r != 'broken' for r in rows):
            print('%-16s %s' % (P, ' | '.join(rows)))
