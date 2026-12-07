# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA 10 Pro low bit rate: ours against Windows on what Windows' encoder writes.

  lbr6.py compare [INDEX...]          every signal: overall difference, frame by frame the worst
  lbr6.py frames SIGNAL INDEX [N]     the worst frames of one, with their blocks
  lbr6.py blocks SIGNAL INDEX [N]     block by block, where ours and Windows' spectra part
"""
import math, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as L
import lbr


def signals(t, seconds=8):
    n = t.rate * seconds
    rng = np.random.default_rng(3)
    tt = np.arange(n) / t.rate
    s = {}
    env = (np.sin(2 * np.pi * 5 * tt) > 0).astype(float) * .9 + .1
    s['gated'] = rng.standard_normal((n, 2)) * 5000 * env[:, None]
    s['noise'] = rng.standard_normal((n, 2)) * 3000
    w = rng.standard_normal((n + 1, 2)) * 3000
    s['hiss'] = w[1:] - w[:-1]
    f = 200 * (16000 / 200) ** (tt / tt[-1])
    ph = 2 * np.pi * np.cumsum(f) / t.rate
    s['sweep'] = np.stack([9000 * np.sin(ph), 9000 * np.cos(ph)], 1)
    s['tone'] = np.stack([6000 * np.sin(2 * np.pi * 1000 * tt), 6000 * np.sin(2 * np.pi * 1500 * tt)], 1)
    s['quiet'] = rng.standard_normal((n, 2)) * 60
    s['mix'] = L.signal(t.rate, 2, seconds)
    return {k: np.round(v).astype(np.int32) for k, v in s.items()}


def diff_db(a, b):
    n = min(len(a), len(b))
    e = a[:n] - b[:n]
    p = (a[:n] ** 2).sum()
    q = (e ** 2).sum()
    return 10 * math.log10(p / q) if q > 0 and p > 0 else 999.0


def report(t, name, x, frames=0):
    pk = L.encode(t, x)
    y = L.decode(t, pk)
    z, dmg = L.ours(t, pk)
    n = min(len(y), len(z))
    F = 2048
    d = np.abs(y[:n] - z[:n]).max(axis=1)
    per = [float(d[i:i + F].max()) for i in range(0, n, F)]
    rows = sorted(range(len(per)), key=lambda i: -per[i])
    bad = sum(1 for p in per if p > 1e-4)
    worst = max(per) if per else 0
    print('%-6s samples %d vs %d damaged %s: %.1f dB, largest difference %.2e, frames off by more than 1e-4: %d of %d' % (name, len(y), len(z), dmg, diff_db(y, z), worst, bad, len(per)), flush=True)
    if frames:
        info = lbr.parsed(t, pk)
        for i in rows[:frames]:
            subs = []
            for k in (i, i + 1):
                if k < len(info) and info[k][2]:
                    subs.append([(s['n'], len(s['ext'])) for s in info[k][2]])
            print('   output frame %d: %.2e; frames %d, %d: %s' % (i, per[i], i, i + 1, subs))
    return y, z, pk


def window(n, nl, nr):
    """A block's 2n-sample window, its slopes as long as the shorter neighbour."""
    w = np.zeros(2 * n)
    sl, sr = min(n, nl), min(n, nr)
    a = n // 2 - sl // 2
    w[a:a + sl] = np.sin(np.pi * (np.arange(sl) + .5) / (2 * sl))
    w[a + sl:n + n // 2 - sr // 2] = 1
    b = n + n // 2 - sr // 2
    w[b:b + sr] = np.cos(np.pi * (np.arange(sr) + .5) / (2 * sr))
    return w


def blocks(t, name, x, want, F=2048):
    """Each block of the frames with the worst difference: where ours and Windows' spectra part."""
    pk = L.encode(t, x)
    y = L.decode(t, pk)
    z, dmg = L.ours(t, pk)
    info = lbr.parsed(t, pk)
    seq = []
    for i, b, log in info:
        if log:
            for s in log:
                seq.append((i, s))
    n = min(len(y), len(z))
    d = np.abs(y[:n] - z[:n]).max(axis=1)
    res = []
    for q, (i, s) in enumerate(seq):
        m = s['n']
        nl = seq[q - 1][1]['n'] if q else m
        nr = seq[q + 1][1]['n'] if q + 1 < len(seq) else m
        at = i * F - F // 2 + s['off'] - m // 2
        if at < 0 or at + 2 * m > n:
            continue
        w = window(m, nl, nr)
        row = []
        for ch in range(2):
            X = L.coefs_at(y, at, m, ch, w)
            Z = L.coefs_at(z, at, m, ch, w)
            e = np.abs(X - Z)
            bad = np.nonzero(e > 1e-5 * (2048 / m))[0]
            row.append((int(bad.min()), int(bad.max()), len(bad), float(e.max())) if len(bad) else None)
        res.append((max(r[3] if r else 0 for r in row), i, s, row, nl, nr))
    bad = [r for r in res if r[0] > 0]
    print('%s: %d blocks of %d differ' % (name, len(bad), len(res)))
    by = {}
    for r in bad:
        by.setdefault(r[2]['n'], []).append(r)
    print('  by size', {k: len(v) for k, v in sorted(by.items())}, 'all', {m: sum(1 for r in res if r[2]['n'] == m) for m in sorted(set(r[2]['n'] for r in res))})
    for r in sorted(bad, key=lambda r: -r[0])[:want]:
        i, s = r[1], r[2]
        print('  frame %d off %d n %d (%d, %d) tops %s ext %d: %s %s' % (i, s['off'], s['n'], r[4], r[5], s['tops'], len(s['ext']), r[3], s['ext'][:34]))
    return [r[1] for r in sorted(bad, key=lambda r: -r[0])]


def main():
    cmd = sys.argv[1]
    if cmd == 'blocks':
        name, i = sys.argv[2], int(sys.argv[3])
        t = lbr.lbr_types()[i]
        blocks(t, name, signals(t)[name], int(sys.argv[4]) if len(sys.argv) > 4 else 12)
        return
    ts = lbr.lbr_types()
    if cmd == 'compare':
        for i in [int(a) for a in sys.argv[2:]] or [12]:
            t = ts[i]
            print(i, t)
            for name, x in signals(t).items():
                report(t, name, x)
    if cmd == 'frames':
        name, i = sys.argv[2], int(sys.argv[3])
        t = ts[i]
        report(t, name, signals(t)[name], int(sys.argv[4]) if len(sys.argv) > 4 else 8)


if __name__ == '__main__':
    main()
