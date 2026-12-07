# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 key frames: whether the 7 bits after the type bit matter, and what the settings' 3-bit field (a slice
count?) does: for each value, which slice reset rules (pattern prediction, DC prediction, AC prediction across a
slice's top edge; w7frame.Model's resets) make random frames match, slice rows taken as rows // count."""
import itertools, random
import numpy as np
import w8lab as E, w7frame as WF


def trial(seed, mbw, mbh, slices, rows, resets, seven=0, n=6):
    rng = random.Random(seed)
    ok = 0
    for t in range(n):
        q = rng.randrange(1, 32)
        m = WF.Model(mbw, mbh, q, rng, acpred_odds=0.5, coded_odds=0.8, max_codes=6,
                     slice_rows=rows if rows < mbh else 0, resets=resets)
        bits = m.frame_bits()
        priv = E.settings(slices=slices, loop=0)
        f = E.picture(priv, 16 * mbw, 16 * mbh, E.i_header(E.switches(priv), q=q, seven=seven) + bits)
        if f is not None and all((f[i].astype(int) == m.planes[i]).all() for i in range(3)):
            ok += 1
    return ok


print('seven bits 1111111:', trial(1, 4, 3, 1, 3, (), seven=127), 'of 6;  1010101:', trial(2, 4, 3, 1, 3, (), seven=85), 'of 6')
options = [()] + [c for r in (1, 2, 3) for c in itertools.combinations(('pattern', 'dc', 'ac'), r)]
mbw, mbh = 3, 8
for slices in range(8):
    res = []
    try:
        trial(0, 1, 1, slices, 1, (), n=1)
    except RuntimeError as e:
        print('field %d: the decoder refuses the settings (%s)' % (slices, e))
        continue
    for rows in sorted({max(1, mbh // max(slices, 1)), mbh}):
        for resets in options:
            k = trial(10 + slices, mbw, mbh, slices, rows, resets)
            if k:
                res.append('rows %d resets %s: %d/6' % (rows, '+'.join(resets) or 'none', k))
    print('field %d (%d rows):' % (slices, mbh), '; '.join(res) or 'nothing matches')
