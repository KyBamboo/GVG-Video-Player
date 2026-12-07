# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""After luma table 0's escape and 00: for each length n, random n-bit strings, and how many decode (the block
ending with them, the frame's tail after), with a few of the coefficient sets they give.

  python esc3_lengths.py [MODE_BITS]    (MODE_BITS: what follows the escape, default 00)
"""
import random, sys
import ac_codes as A

ESC = '0010110'
mode = sys.argv[1] if len(sys.argv) > 1 else '00'
T = A.Table(0)
rng = random.Random(5)
for n in range(6, 27):
    ok, examples = 0, []
    for _ in range(40):
        X = ''.join(rng.choice('01') for _ in range(n))
        f = T.frame(ESC + mode + X)
        if f is not None:
            ok += 1
            c = T.coefs(ESC + mode + X)
            if len(examples) < 3:
                examples.append((X, c))
    print('%2d bits: %2d of 40 decode %s' % (n, ok, examples))
