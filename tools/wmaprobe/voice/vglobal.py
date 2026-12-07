# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Global LS of multi-stage LSP tables from many random measurements, with the stabilization model deciding which
dims are usable (raw prediction unaffected by stabilization, with margin)."""
import numpy as np
import vtab

MS = 0.0125 * np.pi
LO, HI = 0.0015 * np.pi, 0.9985 * np.pi

def usable(raw, margin=0.004):
    p = len(raw)
    ok = np.ones(p, bool)
    if raw[0] < LO + margin: ok[0] = False
    if raw[-1] > HI - margin: ok[-1] = False
    for i in range(1, p):
        if raw[i] - raw[i - 1] < MS + margin:
            ok[i] = False; ok[i - 1] = False
    # anything out of order makes the sort move values: drop all from the first violation on
    if (np.diff(raw) < MS).any():
        first = int(np.nonzero(np.diff(raw) < MS)[0][0])
        ok[first:] = False
    return ok

def solve(sets, meas, sizes, tables, iters=4, log=print):
    """tables: list of arrays (stage s: sizes[s] x p), stage 0 includes the constant; stages >= 1 entry 0 fixed 0."""
    p = meas.shape[1]
    offs = np.cumsum([0] + list(sizes))
    for it in range(iters):
        raws = np.array([sum(tables[s][st[s]] for s in range(len(sizes))) for st in sets])
        new = [t.copy() for t in tables]
        used = 0
        for i in range(p):
            rows, cols, rhs = [], [], []
            for k, st in enumerate(sets):
                ok = usable(raws[k])
                if not ok[i] or abs(meas[k, i] - raws[k, i]) > 0.05:
                    continue
                cols.append([offs[s] + st[s] for s in range(len(sizes))])
                rhs.append(meas[k, i])
            n = len(rhs); used += n
            Am = np.zeros((n, offs[-1]))
            for r, c in enumerate(cols):
                Am[r, c] = 1
            # gauge: stage >= 1 entry 0 = 0 -> drop those columns
            keep = [j for j in range(offs[-1]) if not any(j == offs[s] for s in range(1, len(sizes)))]
            x, *_ = np.linalg.lstsq(Am[:, keep], np.array(rhs), rcond=None)
            full = np.zeros(offs[-1]); full[keep] = x
            # entries never seen keep the old value
            seen = Am.sum(0) > 0
            for s in range(len(sizes)):
                for v in range(sizes[s]):
                    j = offs[s] + v
                    if seen[j] or (s >= 1 and v == 0):
                        new[s][v, i] = full[j]
        tables = new
        pred = np.array([vtab.stabilize(sum(tables[s][st[s]] for s in range(len(sizes)))) for st in sets])
        err = np.abs(pred - meas).max(1)
        log('iteration %d: equations %d; prediction error median %.1e, 99%% %.1e, max %.1e' % (
            it, used, np.median(err), np.percentile(err, 99), err.max()))
    return tables, err
