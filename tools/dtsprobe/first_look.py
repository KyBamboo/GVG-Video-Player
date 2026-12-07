# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Does the black box read hand-built frames, and does its output follow the spec's filter bank?

One subband sample at a time through plain quantizers. Prints the gain between what the spec's
formulas give and what comes out, per subband, and what is left over.
Usage: first_look.py SPEC.pdf AV_LIB_DIR
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import dtslib as L
import spectables

spec, avlib = sys.argv[1], sys.argv[2]
t = spectables.load(spec)
decode = L.oracle(avlib)
for filts, name in ((1, 'perfect'), (0, 'non-perfect')):
    synth = L.Synth(t['fir_perfect'] if filts else t['fir_lossy'])
    abits, scale = 16, 100  # 8192 levels
    v = 1000
    frames, want = [], []
    x = np.zeros((128 * 3, 32))
    for slot in range(0, 3):
        bands = {}
        for n in range(0, 32, 5):
            s = [0] * 32
            s[slot * 3] = v * (1 if n % 2 else -1)
            bands[n] = L.Band(abits=abits, scale=scale, samples=s)
            x[128 * slot + slot * 3, n] = s[slot * 3]
        frames.append(L.frame([(4, bands)] * 4, 32, 32, 128, filts=filts))
        for k in range(1, 4):
            pass
    # four subframes alike: the same pattern at +0, +32, +64, +96
    for slot in range(3):
        for k in range(1, 4):
            x[128 * slot + 32 * k + slot * 3] = x[128 * slot + slot * 3]
    y = decode(frames)
    print(filts, name, 'frames', len(frames), 'output', y.shape, 'peak', np.abs(y).max())
    step = t['step_lossy'][abits] / 2 ** 22
    level = t['rms7'][scale] * step
    expect = synth.forward(x * level)
    n = min(len(expect), y.shape[1])
    gain = (expect[:n] @ y[0, :n]) / (expect[:n] @ expect[:n])
    err = y[0, :n] - gain * expect[:n]
    print('   gain %.12g (1/2^23 is %.12g; ratio %.9f), left over %.1f dB, delay check %s' % (
        gain, 2.0 ** -23, gain * 2 ** 23, 10 * np.log10((err @ err) / (y[0, :n] @ y[0, :n]) + 1e-30),
        int(np.argmax(np.correlate(y[0, :2048], expect[:2048], 'same'))) - 1024))
