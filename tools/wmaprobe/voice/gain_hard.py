# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Hardcoded (universal) gain table by homogeneity: streams with every block at gain k vs gain 40."""
import vdata
import json
import numpy as np
import vlib as V, vstreams as S

t = V.vtypes()[0]
X = (88, 0, 0, 0)
rng = np.random.default_rng(2)
K = 30
idx = [(int(rng.integers(256)), int(rng.integers(256))) for k in range(K)]
def run(g):
    return V.decode(t, S.pack_frames(t, [S.hard(X, i1, g, i2, g) for i1, i2 in idx]))
ref = run(40)
ratio = np.zeros(64); resid = np.zeros(64)
for g in range(64):
    y = run(g)
    r = np.dot(y, ref) / np.dot(ref, ref)
    ratio[g] = r
    resid[g] = np.sqrt(((y - r * ref) ** 2).mean()) / max(np.sqrt((y ** 2).mean()), 1e-9)
print('relative residual of the scaling model: max %.2e (index %d)' % (resid[1:].max(), resid[1:].argmax() + 1))
print('residuals:', np.round(resid, 4).tolist())
print('ratios:', np.round(ratio, 5).tolist())
print('log steps:', np.round(np.diff(np.log(np.maximum(ratio, 1e-9))), 4).tolist())
json.dump(dict(ratio=ratio.tolist()), open(vdata.path('gain_universal.json'), 'w'))
