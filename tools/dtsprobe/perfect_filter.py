# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The perfect-reconstruction filter: the printed coefficients against what the black box does.

One subband sample at a time with FILTS=1, the output taken back to one coefficient per output
sample (each output sample of a response uses exactly one). Prints where they differ.
Usage: perfect_filter.py SPEC.pdf AV_LIB_DIR
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import dtslib as L
import spectables

spec, avlib = sys.argv[1], sys.argv[2]
t = spectables.load(spec)
decode = L.oracle(avlib)
GAIN = 2 ** 0.5 * 128 / 2 ** 23
for filts, key in ((0, 'fir_lossy'), (1, 'fir_perfect')):
    synth = L.Synth(t[key])
    abits, scale, v = 16, 90, 4000
    level = t['rms7'][scale] * t['step_lossy'][abits] / 2 ** 22 * v
    got = np.zeros((32, 512))
    want = synth.responses[:, :512]
    for k in range(32):
        s = [v] + [0] * 31
        f = L.frame([(4, {k: L.Band(abits=abits, scale=scale, samples=s)})] + [(4, {})] * 3, 32, 32, 128, filts=filts)
        y = decode([f, L.frame([(4, {})] * 4, 32, 32, 128, filts=filts)])[0]
        got[k] = y[:512] / GAIN / level
    # each output sample t: the ratio of what came out to what the printed coefficient gives, over all subbands
    num = (got * want).sum(axis=0)
    den = (want * want).sum(axis=0)
    ratio = num / np.where(den > 0, den, 1)
    resid = np.sqrt(((got - want) ** 2).sum()) / np.sqrt((want ** 2).sum())
    print('%s: whole-response difference %.1f dB; overall gain %.8f' % (key, 20 * np.log10(resid + 1e-30), (got * want).sum() / (want * want).sum()))
    big = np.argsort(-np.abs((ratio - 1) * np.sqrt(den)))[:12]
    print('  where it differs most (sample, ratio, printed size):', [(int(i), round(float(ratio[i]), 5), float('%.3g' % np.sqrt(den[i]))) for i in big])
    print('  ratio over the middle of the filter:', [round(float(x), 5) for x in ratio[200:312:16]])
    if filts:
        coef = np.array(t[key])
        # how much of the difference a plain scale or a sign pattern would explain
        d = got - want
        print('  largest difference at', np.unravel_index(np.argmax(np.abs(d)), d.shape), float(np.abs(d).max()))
