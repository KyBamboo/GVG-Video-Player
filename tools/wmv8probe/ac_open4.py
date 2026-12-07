# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Every extension (1-7 bits) of a prefix in intra luma table 2's open branch, decoded with the frame's own tail:
which decode, and the coefficients they give."""
import itertools, sys
import ac_codes as A

t = A.Table(2)
pre = sys.argv[1] if len(sys.argv) > 1 else '0000000001'
for n in range(1, 8):
    for bb in itertools.product('01', repeat=n):
        X = ''.join(bb)
        c = t.coefs(pre + X)
        if c:
            print('%s %-8s %s' % (pre, X, dict(sorted(c.items()))))
