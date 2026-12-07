# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The inter-intra prediction code (intra macroblocks in predicted frames at key-frame bit rates up to 128 kbit/s and
pictures under 320x240): after the AC prediction bit, strings 0, 10, 110, 111, 1100 ... with every DC difference
0. Prints each macroblock's values against its neighbours' block means (left, top) in the reference, luma and chroma.
"""
import itertools
import numpy as np
import w7p as P

ref = P.Ref(6, 5, seed=1, kbit=40)
k = 2 * 6 + 2
mbx, mby = 2, 2
Y, U, V = (p.astype(int) for p in ref.planes)
nb = lambda p, y, x: int(round(p[y:y + 8, x:x + 8].mean()))
print('reference: luma block 0 left %d top %d; U left %d top %d; V left %d top %d' % (
    nb(Y, mby * 16, mbx * 16 - 8), nb(Y, mby * 16 - 8, mbx * 16), nb(U, mby * 8, mbx * 8 - 8), nb(U, mby * 8 - 8, mbx * 8),
    nb(V, mby * 8, mbx * 8 - 8), nb(V, mby * 8 - 8, mbx * 8)))
for extra in ['0', '10', '110', '111'] + [''.join(b) for b in itertools.product('01', repeat=4) if ''.join(b).startswith('11')]:
    f = ref.one(k, '1000000' + '0' + extra + '1111' + '0000')
    if f is None:
        print('%-5s broken' % extra)
        continue
    vals = [sorted(set(int(v) for v in p[mby * s:mby * s + s, mbx * s:mbx * s + s].flatten())) for p, s in zip(f, (16, 8, 8))]
    print('%-5s luma %s U %s V %s' % (extra, vals[0], vals[1], vals[2]))
