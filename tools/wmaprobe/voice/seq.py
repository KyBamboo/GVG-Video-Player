# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Refine the comfort-noise sequence: many silence frames with random LSP sets; alternate per-frame AR fits and
sequence averaging."""
import vdata
import json
import numpy as np
import vlib as V
import vstreams as S
import vsil, vmeas as M
from vmeas import inverse

t = V.vtypes()[0]
rng = np.random.default_rng(11)
good0 = [88, 29, 28, 236, 226, 15, 247, 238, 220, 187]
K = 3000
sets = []
for k in range(K // 3):
    L = (int(rng.choice(good0)), int(rng.integers(64)), int(rng.integers(32)), int(rng.integers(32)))
    sets += [L] * 3
gain = 215
y = V.decode(t, S.pack_frames(t, [S.silence(L, gain) for L in sets]))
print('peak', np.abs(y).max())
offs = [S.prng(fi, 0, 160) for fi in range(len(sets))]
s = np.array(json.load(open("seq_silence2.json"))["s"])
use = [fi for fi in range(1, len(sets)) if fi % 3 != 0]   # steady frames only
for it in range(6):
    acc = np.zeros(1000); wsum = np.zeros(1000)
    res = []
    for fi in use:
        vsil.SEQ = s
        a, g, r = vsil.fit_frame(y, fi, 10)
        res.append(r)
        seg = y[fi * 160 - 10:fi * 160 + 160]
        e = inverse(seg, a)[10:]
        o = offs[fi]
        acc[o:o + 160] += e * g
        wsum[o:o + 160] += g * g
    s_new = acc / np.maximum(wsum, 1e-9)
    print('iteration %d: mean residual %.3f, sequence change rms %.4f, coverage min %d' % (
        it, np.mean(res), np.sqrt(((s_new - s) ** 2)[wsum > 0].mean()), int((wsum > 0).sum())))
    s = np.where(wsum > 0, s_new, s)
json.dump(dict(s=s.tolist(), gain=230), open(vdata.path('seq_silence2.json'), 'w'))
