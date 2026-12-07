# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The escape's three modes (vlc.py's hypotheses), and Windows' inverse DCT next to the exact one.

Random intra blocks of a few coefficients, each written in a forced escape mode, in block 0 (cbpy: block 0
only); the block Windows decodes against the exact IDCT of what was meant. Prints how many fit exactly and the
largest difference."""
import sys
import numpy as np
import ifr, vlc

T = vlc.intra()
BASE = ifr.run(None, cbpy_code='0011', blocks={})
rng = np.random.default_rng(int(sys.argv[1]) if len(sys.argv) > 1 else 3)
QP = 8


def trial(coefs, modes):
    bits = T.block(coefs, modes=modes)
    f = ifr.run(None, qp=QP, cbpy_code='00010', blocks={0: bits})
    if f is None:
        return None
    rest = f[0].astype(int).copy()
    rest[:8, :8] = BASE[0][:8, :8]
    if not (rest == BASE[0]).all():
        return None
    return np.abs(f[0][:8, :8].astype(int) - ifr.block_of(coefs, QP)).max()


for mode in (1, 2, 3):
    ok = fail = 0
    worst = 0
    tried = 0
    while tried < 300:
        n = int(rng.integers(1, 4))
        pos = sorted(rng.choice(np.arange(1, 64), n, replace=False))
        coefs = []
        for p in pos:
            coefs.append((int(p), int(rng.integers(1, 6)) * (1 if rng.random() < 0.5 else -1)))
        # the forced mode on one coefficient, which has to be possible for it
        k = int(rng.integers(0, n))
        modes = [None] * n
        modes[k] = mode
        if mode == 1:  # a level beyond the table's for its run
            last = 1 if k == n - 1 else 0
            run = coefs[k][0] - (coefs[k - 1][0] + 1 if k else 1)
            lm = T.lmax.get((last, run), 0)
            if not lm:
                continue
            coefs[k] = (coefs[k][0], (lm + int(rng.integers(1, 3))) * (1 if rng.random() < 0.5 else -1))
        if mode == 3:
            coefs[k] = (coefs[k][0], int(rng.integers(-60, 61)) or 7)
        try:
            T.block(coefs, modes=modes)
        except ValueError:
            continue
        tried += 1
        e = trial(coefs, modes)
        if e is None:
            fail += 1
            if fail <= 3:
                print('  mode %d failed: %s modes %s' % (mode, coefs, modes))
        else:
            ok += 1
            worst = max(worst, e)
    print('escape mode %d: %d decoded as meant (largest pixel difference from the exact IDCT %d), %d failed' %
          (mode, ok, worst, fail))
