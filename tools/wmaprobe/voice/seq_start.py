# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Sequence entries 0-2 from frame 0 of silence streams (LPC: LSFs halfway between the initial pi(n+1)/11 and X)."""
import vdata
import json
import numpy as np
import vlib as V, vstreams as S
import vsil, vmeas as M, vtab
from vmeas import inverse

t = V.vtypes()[0]
D = vtab.lsp10i_tables()
est = []
for X in ((88, 0, 0, 0), (29, 40, 20, 3), (15, 60, 1, 30), (236, 10, 25, 14)):
    y = V.decode(t, S.pack_frames(t, [S.silence(X, 200)] * 3))
    LX = vtab.stabilize(vtab.lsp10i(X, D))
    init = np.pi * np.arange(1, 11) / 11
    a = M.lpc_from_lsf((init + LX) / 2)
    u = inverse(y[:160], a)
    gs = json.load(open(vdata.path('gain_silence.json')))['gain'][200]
    s = u / gs
    print('X %s: seq[0..5] estimate %s; table %s' % (X, np.round(s[:6], 1).tolist(), np.round(vsil.SEQ[:6], 1).tolist()))
    print('    rest agrees: max |s - SEQ| over 3..159 = %.2f' % np.abs(s[3:160] - vsil.SEQ[3:160]).max())
    est.append(s[:3])
est = np.mean(est, 0)
J = json.load(open(vdata.path('seq_silence2.json')))
J['s'][:3] = est.tolist()
json.dump(J, open(vdata.path('seq_silence2.json'), 'w'))
print('set seq[0..2] =', np.round(est, 2).tolist())
