# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: the smooth prediction's DC terms exactly (x8_accomp_fit.py's setting with code 100, prediction 0): per
block every tuple of the place pairs' values near the least-squares estimate that reproduces it exactly (x8fast's
batch transform), then constants c per pair (term (c D + 2^15) >> 16) chosen pair by pair, each from the values
every block still allows, the blocks' tuples narrowed as they go. Writes data/x8_accomp_both.json."""
import sys, os, json, itertools
import numpy as np
import x8w as W
import x8fast as XF
import x8_accomp_fit as A

A.LEVELS = list(range(2, 111)) + [-l for l in range(2, 111, 3)]
data = A.residuals('100')
ls = A.groups_from_ls(data, thresh=0.0008)
groups, seen = [], set()
for p, s in ls:
    if p in seen:
        continue
    t = (p[1], p[0])
    g = (p, t) if t != p else (p,)
    seen.update(g)
    groups.append((g, s))
print('%d blocks; groups: %s' % (len(data), [(g, round(s * 65536)) for g, s in groups]), flush=True)
K = len(groups)
term = lambda c, D: (c * D + 32768) >> 16
feas = []
for D, r in data:
    est = [s * D for g, s in groups]
    opts = [range(int(round(e)) - 2, int(round(e)) + 3) if i < 4 else ([0] if abs(e) < 0.45 else range(int(round(e)) - 1, int(round(e)) + 2))
            for i, e in enumerate(est)]
    combos = np.array(list(itertools.product(*opts)), dtype=np.int64)
    c = np.zeros((len(combos), 8, 8), dtype=np.int64)
    c[:, 0, 0] = D
    for i, (g, s) in enumerate(groups):
        for p in g:
            c[:, p[0], p[1]] += combos[:, i]
    ok = (XF.idct(c) == r[None]).all(axis=(1, 2))
    feas.append((D, combos[ok]))
print('blocks with no exact tuple: %d' % sum(1 for D, f in feas if len(f) == 0), flush=True)
chosen = []
for i, (g, s) in enumerate(groups):
    c0 = int(round(s * 65536))
    allowed = [c for c in range(c0 - 600, c0 + 601)
               if all(len(f) == 0 or (f[:, i] == term(c, D)).any() for D, f in feas)]
    if not allowed:
        print('group %s: no constant left' % (g,))
        break
    pick = allowed[len(allowed) // 2]
    chosen.append((g, pick, allowed[0], allowed[-1]))
    feas = [(D, f[f[:, i] == term(pick, D)] if len(f) else f) for D, f in feas]
    print('group %s: constants %d..%d (%d), taking %d; blocks still exact: %d' % (
        g, allowed[0], allowed[-1], len(allowed), pick, sum(1 for D, f in feas if len(f))), flush=True)
json.dump([[list(map(list, g)), c, lo, hi] for g, c, lo, hi in chosen], open(os.path.join(W.L.DATA, 'x8_accomp_both.json'), 'w'))
