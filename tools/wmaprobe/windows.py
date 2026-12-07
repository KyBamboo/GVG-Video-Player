# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The window of a block next to blocks of other sizes (tools/wmaprobe).

A block with one coefficient comes out of the decoder as that cosine times
the window; two probes (coefficients 3 and 4, whose zeros differ) give the
window at every sample. The model, which src/wma.c uses: each half is a sine
slope as long as the shorter of the block and that neighbour, centred in the
half, with zeros before it and ones after.
Usage: windows.py
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmalib as w

FMT = w.Format(44100, 2, 128000)  # five block sizes, 2048 to 128
CASES = [([0], 0), ([2, 2, 2, 2], 0), ([2, 2, 2, 2], 3), ([1, 1], 0), ([2, 2, 1], 2), ([1, 2, 2], 0),
         ([4] * 16, 0), ([3, 4, 4, 1, 2], 3), ([3, 4, 4, 1, 2], 0), ([2, 1, 3, 3], 1)]

def measure(sizes, target):
    F = FMT.frame_len
    c = FMT.codes()
    n = FMT.n(sizes[target])
    start = F // 2 + sum(FMT.n(s) for s in sizes[:target]) - n // 2
    t = np.arange(2 * n)
    probes = []
    for k in (3, 4):
        blocks = [{'size': s} for s in sizes]
        blocks[target] = {'size': sizes[target], 'coded': (1, 0), 'gain': 60, 'exps': FMT.bands(sizes[target]) and
                          [36] * len(FMT.bands(sizes[target])), 'coef': c.escape(FMT, 60, 1, k) + c.eob}
        y = w.run(FMT, blocks)[start:start + 2 * n, 0] / FMT.unit(sizes[target])
        probes.append((y, np.cos(np.pi / n * (t + 0.5 + n / 2) * (k + 0.5))))
    # at each sample, from the probe whose cosine is further from zero there
    win = np.array([max(probes, key=lambda p: abs(p[1][i]))[0][i] / max(probes, key=lambda p: abs(p[1][i]))[1][i]
                    for i in range(2 * n)])
    prev = FMT.n(sizes[target - 1]) if target else F
    nxt = FMT.n(sizes[target + 1]) if target + 1 < len(sizes) else F
    return float(np.abs(win - w.window(n, prev, nxt)).max()), n, prev, nxt

if __name__ == '__main__':
    for sizes, target in CASES:
        err, n, prev, nxt = measure(sizes, target)
        print('a %4d block after a %4d one, before a %4d one: largest difference from the model %.1e' % (
            n, prev, nxt, err))
