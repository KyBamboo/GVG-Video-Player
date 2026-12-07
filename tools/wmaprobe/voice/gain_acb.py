# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Pitch gains by readout (16 kHz, 16 LSPs): [zero x3][H hardcoded][P type 14, all blocks idx X, integer pitch
T > 160][F silence]: FCB cancelled by +- averaging; P's excitation = g_p[X] * H's excitation at lag T. Fit g_p (and
H's absolute scale) from F's free response."""
import vdata
import json, sys
import numpy as np
import vlib as V, vstreams as S, vparse as P, vcraft as C, vread, vsil
C.LSP16_I_BITS = (8, 6, 7, 6, 7)
t = V.vtypes()[4]
fmt = P.Fmt(t)
L = (100, 20, 60, 30, 50)
a = vread.lpc_of(t, L, 16)
gu = np.array(json.load(open(vdata.path('gain_universal.json')))['ratio']) * 0.2553
gs = json.load(open(vdata.path('gain_silence.json')))['gain']
i1, i2, G = 30, 120, 50
h = np.concatenate([gu[G] * vsil.SEQ[i1:i1 + 80], gu[G] * vsil.SEQ[i2:i2 + 80]])
# integer-region code with pitch T: (c2 + bp') << 2 with bp' = bp - t1 - t2
c = fmt.conv
t1, t2 = (c[1] - c[0]) << 2, (c[2] - c[1]) << 1
T = 200
bp = t1 + t2 + (T - c[2])
assert P.Parser(fmt, None).conv_pitch(bp) == 4 * T
def synth(x, init):
    buf = list(init[::-1]); out = []
    for v in x:
        acc = v - sum(a[k] * buf[-1 - k] for k in range(16)); buf.append(acc); out.append(acc)
    return np.array(out)
pl = [(1, 1, 0), (0, 2, 0), (1, 3, 0), (1, 1, 0), (0, 2, 0)]
plf = [(1 - s, o, o2) for s, o, o2 in pl]
def stream(X, pp):
    blocks = [dict(pulses=pp, gain=X, bpitch=bp)] + [dict(pulses=pp, gain=X, bpitch_delta=fmt.dhr)] * 7
    descs = [S.hard(L, 17, 0, 17, 0)] * 3 + [S.hard(L, i1, G, i2, G), dict(type=14, lsp=L, blocks=blocks),
                                             S.silence(L, 200), S.silence(L, 200)]
    return S.pack_frames(t, descs)
# components: H alone (its synthesis tail through P and into F) and P's ACB copy
hist = np.concatenate([np.zeros(480), h])           # zero frames, H
acb = np.array([hist[480 + 160 + n - T] for n in range(160)])
eH = np.concatenate([h, np.zeros(160)])
eA = np.concatenate([np.zeros(160), acb])
o = S.prng(5, 0, 160)
eF = gs[200] * vsil.SEQ[o:o + 160]
def col(ex):
    s = synth(np.concatenate([ex, np.zeros(160)]), np.zeros(16))
    return s[320:480]
out = {}
for X in range(128):
    y = (V.decode(t, stream(X, pl)) + V.decode(t, stream(X, plf))) / 2
    zF = synth(np.concatenate([np.zeros(320), eF]), np.zeros(16))[320:480]
    target = y[800:960] - zF
    # columns: H's tail and the ACB copy, through H, P, F (F's excitation separately)
    cH = col(eH); cA = col(eA)
    Xm = np.stack([cH, cA], 1)
    g, *_ = np.linalg.lstsq(Xm, target, rcond=None)
    r = target - Xm @ g
    out[X] = (float(g[0]), float(g[1]), float(np.sqrt((r ** 2).mean())))
    if X % 8 == 0:
        print('idx %3d: H scale %.4f, g_p %.4f, residual %.3f (target rms %.1f)' % (X, g[0], g[1], out[X][2], np.sqrt((target ** 2).mean())))
        sys.stdout.flush()
json.dump(out, open(vdata.path('gp_readout16.json'), 'w'))
