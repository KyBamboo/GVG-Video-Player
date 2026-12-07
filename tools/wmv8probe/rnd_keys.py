# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Whether a key frame restarts WMV 7's rounding alternation: key A, P frames, key B, P frames (all inter, half-pixel
vectors, no residual, so every picture shows its rounding); which rounding of the P frames after B Windows
matches: restarted at 0, or carried on from before B. Also with B's rounding flag 0 or 1 and A's 1."""
import random
import numpy as np
import w8lib as L, w7lab as K, w7frame as WF, w7pframe as P

MBW, MBH = 4, 3


def run(seed, before, after, flip_b):
    rng = random.Random(seed)
    units, want = [], {}
    q0 = rng.randrange(4, 20)
    a = WF.Model(MBW, MBH, q0, rng, acpred_odds=0.3, coded_odds=0.8, max_codes=6)
    units.append(K.i_header(q=q0, kbit=300, per_mb_rl=0, slice_code=23, flip=1) + a.frame_bits())
    prev, rnd = a.planes, 0
    for j in range(before):
        pm = P.PModel(prev, MBW, MBH, 8, rng, rnd, odds=(0, 1, 0), coded_odds=0)
        units.append(K.p_header(q=8, kbit=300) + pm.frame_bits())
        prev, rnd = pm.planes, rnd ^ 1
    carried = rnd
    b = WF.Model(MBW, MBH, q0, rng, acpred_odds=0.3, coded_odds=0.8, max_codes=6)
    units.append(K.i_header(q=q0, kbit=300, per_mb_rl=0, slice_code=23, flip=flip_b) + b.frame_bits())
    states = {}
    bits_after = []
    # the same P frames under each hypothesis (the bits don't depend on the rounding)
    state = rng.getstate()
    last = carried ^ 1 if before else 0  # the last P frame's rounding before B
    hyps = (('restart', 0), ('carry', carried), ('held', last)) if not flip_b else (('restart', 0), ('carry', carried))
    for name, r0 in hyps:
        rng.setstate(state)
        prev, rnd, pics, bits = b.planes, r0, [], []
        for j in range(after):
            pm = P.PModel(prev, MBW, MBH, 8, rng, rnd, odds=(0, 1, 0), coded_odds=0)
            bits.append(K.p_header(q=8, kbit=300) + pm.frame_bits())
            pics.append(pm.planes)
            prev, rnd = pm.planes, rnd ^ 1 if flip_b else rnd
        states[name] = pics
        bits_after = bits
    fr, _ = L.decode('WMV1', 16 * MBW, 16 * MBH, b'', [L.to_bytes(u, '0') for u in units + bits_after])
    got = fr[before + 2:]
    if len(got) != after:
        return 'only %d pictures' % len(fr)
    out = [name for name, pics in states.items()
           if all(all((g[i].astype(int) == w[i]).all() for i in range(3)) for g, w in zip(got, pics))]
    return ' and '.join(out) or 'neither'


for before in (0, 1, 2, 3, 4):
    for flip_b in (1, 0):
        print('%d P frames before B, B rounding flag %d: %s' % (before, flip_b,
                                                               ', '.join(run(s, before, 3, flip_b) for s in (1, 2))))
