# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Targeted re-measurement of suspect 16-LSP table entries, then a global re-solve with all data."""
import vdata
import json
import numpy as np
import vlib as V, vparse as P, vcraft as C
import vlsp, vglobal, vtab

t0 = V.vtypes()[0]
f = P.Fmt(t0)
d2 = bytearray(t0.codec_data); d2[18:22] = (f.flags | 0x1000).to_bytes(4, 'little')
t = V.Made(t0, d2)
C.LSP16_I_BITS = (8, 6, 7, 6, 7)
sizes = [256, 64, 128, 64, 128]
R = json.load(open(vdata.path('lsp16i_random.json'))); sets = [tuple(s) for s in R['sets']]; w = np.array(R['w'])
J = json.load(open(vdata.path('lsp16i_global.json')))
tables = [np.array(J['E0'])] + [np.array(J['D'][str(s)]) for s in range(1, 5)]
raw = np.array([sum(tables[s][st[s]] for s in range(5)) for st in sets])
pred = np.array([vtab.stabilize(r) for r in raw])
err = np.abs(pred - w).max(1)
# usable-equation counts per entry
cnt = [np.zeros(n) for n in sizes]
for k, st in enumerate(sets):
    ok = vglobal.usable(raw[k])
    for s in range(5):
        cnt[s][st[s]] += ok.mean()
# suspects: entries in bad sets or with few usable equations
sus = set()
for k in np.nonzero(err > 0.005)[0]:
    for s in range(5):
        sus.add((s, sets[k][s]))
for s in range(5):
    for v in range(sizes[s]):
        if cnt[s][v] < 6:
            sus.add((s, v))
sus = sorted(sus)
print('suspect entries: %d' % len(sus))
rng = np.random.default_rng(13)
new_sets = []
for s, v in sus:
    cands = []
    for k in range(3000):
        st = [int(rng.integers(n)) for n in sizes]; st[s] = v
        r = sum(tables[q][st[q]] for q in range(5))
        cands.append((np.diff(np.concatenate([[0], r, [np.pi]])).min(), tuple(st)))
    cands.sort(reverse=True)
    new_sets += [c[1] for c in cands[:8]]
wn, _ = vlsp.measure(t, new_sets, reps=3)
all_sets = sets + new_sets
all_w = np.concatenate([w, wn])
json.dump(dict(sets=all_sets, w=all_w.tolist()), open(vdata.path('lsp16i_random.json'), 'w'))
tables, err2 = vglobal.solve(all_sets, all_w, sizes, tables, iters=4)
json.dump(dict(E0=tables[0].tolist(), D={str(s): tables[s].tolist() for s in range(1, 5)}), open(vdata.path('lsp16i_global.json'), 'w'))
e_old = err2[:len(sets)]
print('original 3000 sets: median %.1e, 99%% %.1e, max %.1e' % (np.median(e_old), np.percentile(e_old, 99), e_old.max()))
