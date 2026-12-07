# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The chroma vector of a field P macroblock's vector (fp.py's pair over a textured I field, NUMREF 0: the bottom field
from the top one): the macroblock (2, 2) one vector (random), the others none coded; the luma vector read from the
output (less the other field's (0, 2)), and every chroma vector whose bilinear prediction from the top field's chroma
is the output's.

  python fp_chroma.py [N]
"""
import sys
import numpy as np
import fp as P, fp_pred as FP, ifp_mode as Mo

SEED = 101
N = P.MBW * P.MBH

if __name__ == '__main__':
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 24
    rng = np.random.default_rng(7)
    for k in range(n):
        v = (int(rng.integers(-12, 13)), int(rng.integers(-12, 13)))
        s = P.p_head(mvmode='1mv', mbmodetab=0)
        for i in range(N):
            s += FP.CODES['1mv'] + Mo.mv_bits(*v) if i == 2 * P.MBW + 2 else FP.CODES['1mv0']
        f = P.decode(s, seed=SEED)
        if P.broken(f):
            print(v, 'broken')
            continue
        lum = P.find_at(P.field_of(f, 1), 2, 2, seed=SEED)
        print('luma %s (seen %s) -> chroma %s' % (v, lum, P.find_chroma(f, 2, 2, seed=SEED)), flush=True)
