# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""A long stream: an I frame and then hundreds of random P frames (pcheck.random_p, with residuals), each predicted
from the one before, so that whatever the decoder counts per VOP goes past 8 bits (its per-macroblock packet stamps
once did, and vector prediction broke after 255 VOPs). Ours against the model, frame by frame, exactly.

long_check.py [seed] [frames]"""
import sys
import numpy as np
import pcheck, pfr
from mp4vlib import Vol, vos_vo_vol, ours


def main():
    rng = np.random.default_rng(int(sys.argv[1]) if len(sys.argv) > 1 else 1)
    n = int(sys.argv[2]) if len(sys.argv) > 2 else 600
    w, h = 48, 32
    v = Vol(w, h)
    b = vos_vo_vol(v)
    ref = pfr.iframe(v, pfr.tiles(rng, w, h), b)
    units, pics = [b.bytes()], [ref]
    for t in range(1, n):
        pf = pcheck.random_p(rng, v, True)
        pf.time = t % v.resolution
        pf.rounding = t % 2
        units.append(pf.encode(ref))
        ref = pf.picture
        pics.append(ref)
    got, damaged, size = ours(units)
    bad = [k for k, (g, m) in enumerate(zip(got, pics)) if any(not (g[i].astype(int) == m[i]).all() for i in range(3))]
    print('%d frames from ours of %d, %d damaged; %d differ from the model%s' %
          (len(got), n, damaged, len(bad), ', the first: %d' % bad[0] if bad else ''))
    sys.exit(1 if bad or len(got) != n else 0)


if __name__ == '__main__':
    main()
