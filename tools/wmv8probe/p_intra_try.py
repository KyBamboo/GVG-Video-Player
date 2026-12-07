# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""An intra macroblock (code 1000000, from p_intra_mb.py) in a hand-built predicted frame, with every DC difference 0:
at a key-frame bit rate of 300 and of 40 kbit/s, and 0, 1 or 2 extra bits after the AC prediction bit. Prints the
macroblock's values (flat 128 expected if its DC predictors are the defaults)."""
import itertools
import numpy as np
import w7p as P

ZERO_BLOCKS = '1111' + '0000'
for kbit in (300, 40):
    ref = P.Ref(6, 5, seed=1, kbit=kbit)
    k = 2 * 6 + 2
    for extra in [''] + [''.join(b) for n in (1, 2) for b in itertools.product('01', repeat=n)]:
        f = ref.one(k, '1000000' + '0' + extra + ZERO_BLOCKS)
        if f is None:
            print('kbit %3d, extra %-3r: broken' % (kbit, extra))
            continue
        mbx, mby = k % 6, k // 6
        vals = [sorted(set(int(v) for v in p[mby * s:mby * s + s, mbx * s:mbx * s + s].flatten()))
                for p, s in zip(f, (16, 8, 8))]
        print('kbit %3d, extra %-3r: macroblock values %s' % (kbit, extra, [v if len(v) < 5 else '%d values' % len(v) for v in vals]))
