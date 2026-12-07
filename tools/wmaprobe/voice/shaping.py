# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Shaping filter magnitude vs the LPC's normalized log-spectral depth, over many LSP sets (8 kHz hardcoded)."""
import vdata
import json, sys
import numpy as np
import vlib as V, vwien, vtab, vmeas as M, vread
t = V.vtypes()[0]
D = vtab.lsp10i_tables()
rng = np.random.default_rng(5)
data = []
cands = []
while len(cands) < 40:
    v = (int(rng.integers(256)), int(rng.integers(64)), int(rng.integers(32)), int(rng.integers(32)))
    w = vtab.stabilize(vtab.lsp10i(v, D))
    if np.diff(np.concatenate([[0], w, [np.pi]])).min() > 0.08:
        cands.append(v)
for L in cands:
    f, r, sig = vwien.measure(t, L, taps=64)
    a = vread.lpc_of(t, L, 10, reps=3)
    data.append(dict(L=L, f=f.tolist(), a=a.tolist(), res=r, sig=sig))
    print('LSP %s: residual %.3f of %.1f, f energy %.3f' % (L, r, sig, (f ** 2).sum()))
    sys.stdout.flush()
json.dump(data, open(vdata.path('wiener_data8k.json'), 'w'))
