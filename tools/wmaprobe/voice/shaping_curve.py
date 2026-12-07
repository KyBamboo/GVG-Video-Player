# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Shared curve with one global constant (no per-filter normalization)."""
import vdata
import json
import numpy as np
data = json.load(open(vdata.path('wiener_data8k.json')))
nb = 32
rows, rhs = [], []
for d in data:
    a = np.array(d['a']); f = np.array(d['f'])
    A = np.fft.rfft(np.concatenate([[1], a]), 128)
    Lp = np.log10(np.abs(A) ** 2)
    mx, mn = Lp.max(), Lp.min(); r = mx - mn
    dep = (mx - Lp) / r
    lF = np.log10(np.abs(np.fft.rfft(f, 128)))
    for n in range(65):
        row = np.zeros(nb + 1)
        row[min(int(dep[n] * nb), nb - 1)] = r * 5 / 13
        row[nb] = 1
        rows.append(row); rhs.append(lF[n])
X = np.array(rows); Y = np.array(rhs)
sol, *_ = np.linalg.lstsq(X, Y, rcond=None)
res = Y - X @ sol
print('global constant %.4f; residual rms %.4f' % (sol[nb], np.sqrt((res ** 2).mean())))
print('curve', np.round(sol[:nb], 4).tolist())
json.dump(dict(curve=sol[:nb].tolist(), c0=float(sol[nb])), open(vdata.path('wiener_curve8k.json'), 'w'))
