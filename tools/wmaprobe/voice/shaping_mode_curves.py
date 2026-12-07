# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Shaping modes 5-7 in terms of the mode-0 model: log10|F| = scale M0 + g(w) + c_s + sum_j (t0j + t1j range +
t2j r1) cos(j w), j = 1-3, with M0 = 5/13 x range x curve(depth) (our model of modes 0-4, wiener_curve8k.json), range
the LPC spectrum's log10 range, r1 the LPC's lag-1 correlation, c_s a constant per LSP set (the filters are normalised).
Linear least squares over the sets of shaping_modes.py, measured at 8 kHz with the mode bits changed (python
shaping_mode_curves.py native fits each mode on the type that uses it instead: 16 kHz 12 and 16 kbit/s, 22 kHz; those
crafted streams code their LSPs with the less precise independent 16-LSP tables, so the fitted filters take in LPC
errors, and Windows' real streams match the 8 kHz fits better). Writes data/mode_shape2.json; also reports how well M0
alone fits modes 0-4 at 8 and 16 kHz."""
import vdata
import json, sys
import numpy as np

curve = np.array(json.load(open(vdata.path('wiener_curve8k.json')))['curve'])

def m0(a):
    ac = np.r_[1, a]
    lp = np.log10(np.maximum(np.abs(np.fft.rfft(ac, 128)) ** 2, 1e-30))
    mx, mn = lp.max(), lp.min()
    r = mx - mn
    x = (mx - lp) / r * 32 - 0.5
    i = np.clip(np.floor(x).astype(int), 0, 30)
    x = np.clip(x, 0, 31)
    i = np.where(x >= 31, 30, i)
    c = curve[i] + (x - i) * (curve[i + 1] - curve[i])
    return 5 / 13 * r * c, r, np.dot(ac[:-1], ac[1:]) / np.dot(ac, ac)

def fit(name, J, free_scale=True):
    d = json.load(open(vdata.path(name)))
    S, N = len(d), 65
    w = np.pi * np.arange(N) / 64
    M, R, R1, Y = [], [], [], []
    for x in d:
        mm, r, r1 = m0(np.array(x['a']))
        M.append(mm), R.append(r), R1.append(r1)
        Y.append(np.log10(np.abs(np.fft.rfft(np.array(x['f']), 128))))
    M, R, R1, Y = map(np.array, (M, R, R1, Y))
    if not free_scale:  # M0 alone: only the per-set constant is fitted
        res = Y - M
        res -= res.mean(1, keepdims=True)
        return np.sqrt((res ** 2).mean()), None
    X = np.zeros((S * N, 1 + N + S + 3 * J))
    for s in range(S):
        for n in range(N):
            row = s * N + n
            X[row, 0] = M[s, n]
            X[row, 1 + n] = 1
            X[row, 1 + N + s] = 1
            for j in range(J):
                cj = np.cos((j + 1) * w[n])
                X[row, 1 + N + S + 3 * j:1 + N + S + 3 * j + 3] = [cj, cj * R[s], cj * R1[s]]
    sol, *_ = np.linalg.lstsq(X, Y.reshape(-1), rcond=None)
    e = np.sqrt(((Y.reshape(-1) - X @ sol) ** 2).mean())
    g = sol[1:1 + N] - sol[1:1 + N].mean()
    return e, dict(alpha=float(sol[0]), g=g.tolist(), tilt=sol[1 + N + S:].reshape(-1, 3).tolist(), rms=float(e))

for name in ('wiener_data8k_m0.json', 'wiener_data_t4_m0.json'):
    print('%-26s M0 alone: rms %.4f' % (name, fit(name, 0, False)[0]))
out = {}
native = 'native' in sys.argv[1:]
for m, name in ((5, 'wiener_data_t4_m5.json'), (6, 'wiener_data_t5_m6.json'), (7, 'wiener_data_t6_m7.json')):
    if not native:
        name = 'wiener_data8k_m%d.json' % m
    for J in (0, 1, 2, 3):
        e, p = fit(name, J)
        print('mode %d (%s), %d tilt orders: rms %.4f, scale %.3f' % (m, name, J, e, p['alpha']))
    out[m] = p
json.dump(out, open(vdata.path('mode_shape2.json'), 'w'))
print('wrote', vdata.path('mode_shape2.json'))
