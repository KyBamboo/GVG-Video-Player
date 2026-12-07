# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Stage 0: keep unclamped measurements, re-plan the clamped entries from the refined estimates, iterate."""
import vdata
import json, itertools
import numpy as np
import vlib as V
import vlsp

t = V.vtypes()[0]
raw = json.load(open(vdata.path('lsp10i_s123_final.json')))
D = {}
for s in (1, 2, 3):
    A = np.array(raw['b88_s%d' % s]); B = np.array(raw['b29_s%d' % s])
    D[s] = ((A - A[0]) + (B - B[0])) / 2
prev = json.load(open(vdata.path('lsp10i_s0.json')))
MS = 0.0125 * np.pi

def clamped(w):
    g = vlsp.gaps(w[None])[0]
    return bool((np.abs(g[1:-1] - MS) < 2e-4).any() or g[0] < 0.006 or g[-1] < 0.006)

def rest_sum(s):
    return D[1][s[1]] + D[2][s[2]] + D[3][s[3]]

meas = {v: [] for v in range(256)}     # v0 -> list of D0 estimates from clean measurements
for key_s, key_w in (('sets1', 'w1'), ('sets2', 'w2')):
    for s, w in zip(prev[key_s], prev[key_w]):
        w = np.array(w)
        if not clamped(w):
            meas[s[0]].append(w - rest_sum(s))
cands = list(itertools.product(range(0, 64, 3), range(0, 32, 2), range(0, 32, 2)))
for rnd in range(4):
    est = {v: (np.mean(meas[v], 0) if meas[v] else None) for v in range(256)}
    need = [v for v in range(256) if len(meas[v]) < 2]
    print('round %d: entries with < 2 clean measurements: %d' % (rnd, len(need)))
    if not need:
        break
    sets = []
    for v in need:
        base = est[v]
        if base is None:
            # fall back: any measurement (clamped) as a rough estimate
            s = prev['sets1'][v]
            base = np.array(prev['w1'][v]) - rest_sum(s)
        scores = []
        for r in cands:
            w = base + D[1][r[0]] + D[2][r[1]] + D[3][r[2]]
            g = np.diff(np.concatenate([[0], w, [np.pi]]))
            scores.append((g.min(), r))
        scores.sort(reverse=True)
        used = [tuple(x) for x in (prev['sets1'][v][1:], prev['sets2'][v][1:])]
        picks = [r for g, r in scores if r not in used][:2]
        sets += [(v,) + r for r in picks]
    w, res = vlsp.measure(t, sets, shifts=(0, 9))
    for s, wv in zip(sets, w):
        if not clamped(wv):
            meas[s[0]].append(wv - rest_sum(s))
est = np.array([np.mean(meas[v], 0) for v in range(256)])
spread = np.array([np.abs(np.array(meas[v]) - est[v]).max() if len(meas[v]) > 1 else np.nan for v in range(256)])
print('clean measurement counts: min %d; consistency between rests: median %.1e, max %.1e' % (
    min(len(meas[v]) for v in range(256)), np.nanmedian(spread), np.nanmax(spread)))
json.dump(dict(D0=est.tolist(), n=[len(meas[v]) for v in range(256)], spread=spread.tolist()), open(vdata.path('lsp10i_s0_final.json'), 'w'))
