# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""H's absolute scale by its own readout, then the pitch gains refitted with it fixed."""
import vdata
import json
import numpy as np
import vlib as V, vstreams as S, vparse as P, vcraft as C, vread, vsil
C.LSP16_I_BITS = (8, 6, 7, 6, 7)
exec(open('v168.py').read().split('out = {}')[0])   # reuse setup (t, L, a, h, T, bp, synth, stream, columns)
descs = [S.hard(L, 17, 0, 17, 0)] * 3 + [S.hard(L, i1, G, i2, G), S.silence(L, 200), S.silence(L, 200)]
y = V.decode(t, S.pack_frames(t, descs))
o4 = S.prng(4, 0, 160)
eF4 = gs[200] * vsil.SEQ[o4:o4 + 160]
zF = synth(np.concatenate([np.zeros(160), eF4]), np.zeros(16))[160:320]
target = y[640:800] - zF
cH = synth(np.concatenate([h, np.zeros(160)]), np.zeros(16))[160:320]
hs = np.dot(target, cH) / np.dot(cH, cH)
print('H scale from its own readout: %.5f (residual %.3f)' % (hs, np.sqrt(((target - hs * cH) ** 2).mean())))
out = {}
for X in range(128):
    yy = (V.decode(t, stream(X, pl)) + V.decode(t, stream(X, plf))) / 2
    zF = synth(np.concatenate([np.zeros(320), eF]), np.zeros(16))[320:480]
    target = yy[800:960] - zF - hs * col(eH)
    cA = col(eA)
    g = np.dot(target, cA) / np.dot(cA, cA)
    out[X] = float(g)
json.dump(dict(hscale=hs, gp=[out[i] for i in range(128)]), open(vdata.path('gp_readout16.json'), 'w'))
print('g_p:', np.round([out[i] for i in range(128)], 4).tolist())
