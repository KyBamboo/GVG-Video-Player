# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""AW frames (type 2, the 5 kbit/s streams' voiced frames), ours against Windows.

  python aw.py codes     every start code (0-93) at four pitches
  python aw.py random    150 frames with every field random
  python aw.py single    the single pulse's index, all values, in block 0 (5 bits) and block 1 (3 bits)

Each AW frame follows two silence frames at gain 0 (no pitch history to copy) at a nearly flat LSP set, so A(z)
applied to the output shows the pulses themselves: the excitation estimates of Windows' output and of our synthesis
are compared block by block (correlation; > 0.95 is a match, the rest is the postfilter's state left from the AW frame
before, which our postfiltered output shows the same way). What these established: the spreads' field comes before
the single pulse's index and sign; the single pulse is the index-th position not covered by the train's spreads
(nothing is excluded in block 1 after a train in block 0), the first free one from the block's start once past its
end, position 0 when none is left; a negative train count is 0."""
import sys
import numpy as np
import vawp, vawx

fmt = vawp.fmt
mode = sys.argv[1] if len(sys.argv) > 1 else 'codes'
rng = np.random.default_rng(11)

def corr(a, b):
    return np.dot(a, b) / np.sqrt(np.dot(a, a) * np.dot(b, b) + 1e-9)

if mode in ('codes', 'random'):
    frames = [vawx.frame(rng, fmt, vawp.LF, 50, code=0, gain=6)]   # a first frame: the output starts quiet
    keys = [None]
    if mode == 'codes':
        for code in range(94):
            for cur in (30, 61, 97, 140):
                frames.append(vawx.frame(rng, fmt, vawp.LF, cur - fmt.min_pitch, code=code, gain=6))
                keys.append((code, cur))
    else:
        for k in range(150):
            pc, code = int(rng.integers(0, 1 << fmt.pitch_bits)), int(rng.integers(0, 94))
            frames.append(vawx.frame(rng, fmt, vawp.LF, pc, code=code, gain=6))
            keys.append((code, fmt.min_pitch + pc))
    res = vawp.run(frames)
    bad = []
    for k, (ew, eo) in zip(keys, res):
        if k is None:
            continue
        c = [corr(ew[b * 80:(b + 1) * 80], eo[b * 80:(b + 1) * 80]) for b in range(2)]
        if min(c) < 0.95:
            bad.append((k, np.round(c, 2).tolist()))
    print('%d of %d frames with a block below 0.95:' % (len(bad), len(keys) - 1))
    for (code, cur), c in bad:
        print('  code %d, pitch %d: %s' % (code, cur, c))
else:
    configs = [(86, 46, 3504, 3926), (50, 3, 3374, 505), (118, 8, 2142, 1321), (39, 6, 1412, 2886)]
    frames, keys = [], []
    for cur, code, v0, v1 in configs:
        for ai in range(32):
            frames.append(vawx.frame(rng, fmt, vawp.LF, cur - fmt.min_pitch, code=code, gain=6, val=(v0, v1),
                                     aidx=(ai, 3), sign=(1, 0)))
            keys.append((cur, code, 0, ai))
        for ai in range(8):
            frames.append(vawx.frame(rng, fmt, vawp.LF, cur - fmt.min_pitch, code=code, gain=6, val=(v0, v1),
                                     aidx=(15, ai), sign=(0, 0)))
            keys.append((cur, code, 1, ai))
    frames = [frames[0]] + frames
    keys = [None] + keys
    res = vawp.run(frames)
    differ = 0
    for k, (ew, eo), ep in zip(keys, res, vawp.last_pf):
        if k is None:
            continue
        b = k[2]  # against our postfiltered output, which has the postfilter's state from the frame before too
        xw, xo = ew[b * 80:(b + 1) * 80], ep[b * 80:(b + 1) * 80]
        pw = np.where(np.abs(xw) > 0.4 * np.abs(xw).max())[0].tolist()
        po = np.where(np.abs(xo) > 0.4 * np.abs(xo).max())[0].tolist()
        if pw != po:
            differ += 1
            print('pitch %d code %d block %d index %d: Windows %s, ours %s' % (*k, pw, po))
    print('%d of %d single-pulse placements differ' % (differ, len(keys) - 1))
