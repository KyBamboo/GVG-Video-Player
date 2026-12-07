# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Reset FCB gains (all 128) and block-7 predicted gains (w0 experiment) at 16 kHz with background subtraction."""
import vdata
import json, sys
import numpy as np
import vlib as V, vstreams as S, vparse as P, vcraft as C, vread, vsil
C.LSP16_I_BITS = (8, 6, 7, 6, 7)
t = V.vtypes()[4]
fmt = P.Fmt(t)
L = (100, 20, 60, 30, 50)
a = vread.lpc_of(t, L, 16)
gs = json.load(open(vdata.path('gain_silence.json')))['gain']
def synth(x, init):
    buf = list(init[::-1]); out = []
    for v in x:
        acc = v - sum(a[k] * buf[-1 - k] for k in range(16)); buf.append(acc); out.append(acc)
    return np.array(out)
o = S.prng(4, 0, 160)
eF = gs[200] * vsil.SEQ[o:o + 160]
zF = synth(np.concatenate([np.zeros(160), eF]), np.zeros(16))[160:320]
def readout(Pframes):
    ys = [V.decode(t, S.pack_frames(t, [S.hard(L, 17, 0, 17, 0)] * 3 + [Pf, S.silence(L, 200), S.silence(L, 200)])) for Pf in Pframes]
    return np.mean(ys, 0)[640:800] - zF
bg = readout([S.hard(L, 17, 0, 17, 0)])
def pulses_col(pl, base):
    c = np.zeros(160)
    for k_, (s_, o_, o2_) in enumerate(pl):
        c[base + k_ + 5 * o_] += 1 if s_ else -1
    return synth(np.concatenate([c, np.zeros(160)]), np.zeros(16))[160:320]
# 1. reset gains: type 8 block 0 (pulses at its end), block 1 idx 99 cancelled
pl = [(1, 15, 0), (0, 15, 0), (1, 15, 0), (1, 14, 0), (0, 15, 0)]
plf = [(1 - s_, o_, o2_) for s_, o_, o2_ in pl]
col0 = pulses_col(pl, 0)
gr = []
for X in range(128):
    fr = [dict(type=8, lsp=L, blocks=[dict(pulses=pl, gain=X, bpitch=(1 << fmt.bbits) - 1), dict(pulses=p1, gain=99, bpitch_delta=fmt.dhr)]) for p1 in (pl, plf)]
    tg = readout(fr) - bg
    gr.append(float(np.dot(tg, col0) / np.dot(col0, col0)))
print('reset gains: g(7) %.2f g(0) %.2f g(99) %.3f' % (gr[7], gr[0], gr[99]))
sys.stdout.flush()
# 2. block 7 of a type 14 frame, block 6 idx A, others idx 60, all pulses but block 7's cancelled
p7 = [(1, 3, 0), (0, 3, 0), (1, 3, 0), (1, 2, 0), (0, 3, 0)]
col7 = pulses_col(p7, 140)
po = [(1, 1, 0), (0, 2, 0), (1, 0, 0), (1, 1, 0), (0, 3, 0)]
pof = [(1 - s_, o_, o2_) for s_, o_, o2_ in po]
g7 = []
for A in range(128):
    fr = []
    for pp in (po, pof):
        blocks = []
        for b in range(8):
            gi = 7 if b == 7 else (A if b == 6 else 60)
            d_ = dict(pulses=p7 if b == 7 else pp, gain=gi)
            d_['bpitch' if b == 0 else 'bpitch_delta'] = (1 << fmt.bbits) - 1 if b == 0 else fmt.dhr
            blocks.append(d_)
        fr.append(dict(type=14, lsp=L, blocks=blocks))
    tg = readout(fr) - bg
    g7.append(float(np.dot(tg, col7) / np.dot(col7, col7)))
json.dump(dict(g_reset=gr, g7=g7), open(vdata.path('gains16_bg.json'), 'w'))
lg = np.log(np.maximum(gr, 1e-9)); l7 = np.log(np.maximum(g7, 1e-9))
ok = np.array(gr) > 2
A_ = np.stack([lg[ok], np.ones(ok.sum())], 1)
s, *_ = np.linalg.lstsq(A_, l7[ok], rcond=None)
print('block 7 log gain vs block 6 log reset gain: slope %.5f, max |res| %.5f (over %d indices)' % (s[0], np.abs(l7[ok] - A_ @ s).max(), ok.sum()))
