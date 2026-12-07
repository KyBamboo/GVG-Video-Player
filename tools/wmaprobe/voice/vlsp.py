# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""LSP table measurement through silence frames."""
import numpy as np
import vlib as V, vstreams as S, vcraft as C, vparse as P
import vsil, vmeas as M

def measure(t, sets, reps=6, shifts=(0,), gains=(215, 200, 185, 170), limit=None):
    """Mean LSFs for each LSP index tuple over len(shifts) runs (frame-counter shifts) x reps steady frames."""
    p = P.Fmt(t).lsps
    acc = np.zeros((len(sets), p))
    res_all = np.zeros(len(sets))
    for shift in shifts:
        todo = list(range(len(sets)))
        for gain in gains:
            if not todo:
                break
            lead = sets[todo[0]]
            descs = [S.silence(lead, gain)] * shift
            for k in todo:
                descs += [S.silence(sets[k], gain)] * (reps + 1)
            y = V.decode(t, S.pack_frames(t, descs))
            again = []
            for j, k in enumerate(todo):
                base = shift + j * (reps + 1)
                peak = np.abs(y[base * 160:(base + reps + 1) * 160]).max()
                ws, worst = [], 0
                for r in range(reps):
                    a, g, res = vsil.fit_frame(y, base + 1 + r, p)
                    norm = res / (0.2887 * np.sqrt(1 + (a ** 2).sum()))
                    worst = max(worst, norm)
                    wl = M.lsf_robust(a)
                    if len(wl) != p:
                        worst = 99
                        continue
                    ws.append(wl)
                if (peak >= 32767 or worst > 2.5 or not ws) and gain != gains[-1]:
                    again.append(k)
                elif ws:
                    acc[k] += np.mean(ws, 0)
                    res_all[k] = max(res_all[k], worst)
            todo = again
    return acc / len(shifts), res_all

def gaps(w):
    return np.diff(np.concatenate([np.zeros((len(w), 1)), w, np.full((len(w), 1), np.pi)], 1), axis=1)

MS = 0.0125 * np.pi

def clamped(w):
    g = gaps(np.atleast_2d(w))
    return (np.abs(g[:, 1:-1] - MS) < 3e-4).any(1) | (g[:, 0] < 0.006) | (g[:, -1] < 0.006)

def measure_vq(t, sizes, log=print, shifts=(0, 9), reps=6):
    """Multi-stage vector VQ: returns E0[v0] (stage 0 incl. constant) and D[s][v] (s >= 1, relative to entry 0)."""
    import itertools
    ns = len(sizes)
    # 1. random search for well-spaced index sets; stage 0 sweep on the best rest
    rng0 = np.random.default_rng(2)
    rs = [tuple(int(rng0.integers(n)) for n in sizes) for k in range(400)]
    wr, _ = measure(t, rs, reps=1)
    mgr = gaps(wr).min(1)
    good = [rs[k] for k in np.argsort(-mgr)[:12]]
    log('random search: best min gaps %s' % np.round(np.sort(mgr)[::-1][:4], 4).tolist())
    rest0 = good[0][1:]
    sets = [(v,) + rest0 for v in range(sizes[0])]
    W0, _ = measure(t, sets, reps=1)
    mg = gaps(W0).min(1)
    order = [int(v) for v in np.argsort(-mg)]
    log('stage 0 sweep on rest %s: best min gaps %s' % (rest0, np.round(mg[order[:4]], 4).tolist()))
    # 2. stages >= 1 on bases until each entry has 2 clean measurements
    D = {}
    for s in range(1, ns):
        meas = {v: [] for v in range(sizes[s])}
        for g in good:
            need = [v for v in range(sizes[s]) if len(meas[v]) < 2]
            if not need:
                break
            sets = []
            for v in [0] + need:
                L = list(g); L[s] = v; sets.append(tuple(L))
            w, _ = measure(t, sets, reps=reps, shifts=shifts)
            if clamped(w[0]).any():
                continue
            cl = clamped(w)
            for k, v in enumerate([0] + need):
                if not cl[k] and v != 0:
                    meas[v].append(w[k] - w[0])
        meas[0] = [np.zeros(len(W0[0]))] * 2
        miss = [v for v in range(sizes[s]) if not meas[v]]
        D[s] = np.array([np.mean(meas[v], 0) if meas[v] else np.full(len(W0[0]), np.nan) for v in range(sizes[s])])
        sp = [np.abs(meas[v][0] - meas[v][1]).max() for v in range(sizes[s]) if len(meas[v]) > 1]
        log('stage %d: entries without a clean measurement %d; two-base consistency median %.1e max %.1e' % (
            s, len(miss), np.median(sp), max(sp)))
    # 3. stage 0 with well-spaced rests
    def rest_sum(r):
        return sum(D[s][r[s - 1]] for s in range(1, ns))
    meas = {v: [] for v in range(sizes[0])}
    est = {v: W0[v] - rest_sum(rest0) for v in range(sizes[0])}
    rng = np.random.default_rng(1)
    cands = [tuple(int(rng.integers(sizes[s])) for s in range(1, ns)) for k in range(3000)]
    tried = {v: set() for v in range(sizes[0])}
    for rnd in range(6):
        need = [v for v in range(sizes[0]) if len(meas[v]) < 2]
        if not need:
            break
        sets = []
        for v in need:
            scores = []
            for r in cands:
                if r in tried[v]:
                    continue
                w = est[v] + rest_sum(r)
                scores.append((np.diff(np.concatenate([[0], w, [np.pi]])).min(), r))
            scores.sort(reverse=True)
            for g, r in scores[:2]:
                tried[v].add(r)
                sets.append((v,) + r)
        w, _ = measure(t, sets, reps=reps, shifts=shifts)
        cl = clamped(w)
        for k, st in enumerate(sets):
            if not cl[k]:
                meas[st[0]].append(w[k] - rest_sum(st[1:]))
                est[st[0]] = np.mean(meas[st[0]], 0)
        log('stage 0 round %d: measured %d sets, entries still short %d' % (rnd, len(sets), sum(len(meas[v]) < 2 for v in range(sizes[0]))))
    E0 = np.array([np.mean(meas[v], 0) if meas[v] else np.full(len(W0[0]), np.nan) for v in range(sizes[0])])
    sp = [np.abs(meas[v][0] - meas[v][1]).max() for v in range(sizes[0]) if len(meas[v]) > 1]
    log('stage 0: two-rest consistency median %.1e max %.1e' % (np.median(sp), max(sp)))
    return E0, D
