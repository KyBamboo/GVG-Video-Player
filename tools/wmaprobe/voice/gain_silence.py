# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Silence gains, precise: A fixed from high-gain frames of the same LSP set; g by LS over many frames per index."""
import vdata
import json
import numpy as np
import vlib as V, vstreams as S
import vsil
from vmeas import inverse

t = V.vtypes()[0]
X = (88, 0, 0, 0)
y = V.decode(t, S.pack_frames(t, [S.silence(X, 215)] * 8))
a = np.mean([vsil.fit_frame(y, fi, 10)[0] for fi in range(1, 8)], 0)
seq = vsil.SEQ
gains = np.zeros(256); err = np.zeros(256)
for g0 in range(0, 256, 16):
    nrep = 40 if g0 < 64 else (12 if g0 < 160 else 4)
    descs = [S.silence(X, 215)] * 2
    for g in range(g0, g0 + 16):
        descs += [S.silence(X, g)] * (nrep + 1)
    y = V.decode(t, S.pack_frames(t, descs))
    u = inverse(y, a)
    for k, g in enumerate(range(g0, g0 + 16)):
        num = den = 0.0
        ests = []
        for r in range(nrep):
            fi = 2 + k * (nrep + 1) + 1 + r
            o = S.prng(fi, 0, 160)
            e = u[fi * 160:fi * 160 + 160]
            s = seq[o:o + 160]
            ests.append(np.dot(e, s) / np.dot(s, s))
        gains[g] = np.mean(ests)
        err[g] = np.std(ests) / np.sqrt(nrep)
print('relative errors: median %.1e, worst %.1e at %d' % (np.median(err / gains), (err / gains).max(), (err / gains).argmax()))
json.dump(dict(gain=gains.tolist(), err=err.tolist()), open(vdata.path('gain_silence.json'), 'w'))
lg = np.log(gains)
print('gains 0..15:', np.round(gains[:16], 6).tolist())
print('log steps 0..40:', np.round(np.diff(lg[:41]), 4).tolist())
print('log steps 100..140:', np.round(np.diff(lg[100:141]), 4).tolist())
print('log steps 215..255:', np.round(np.diff(lg[215:256]), 4).tolist())
