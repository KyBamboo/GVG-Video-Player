# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA 10 Pro low bit rate at 32 kHz (0x20c6): a corpus of the encoder's extended headers, for working out their syntax.

  lbr11.py corpus OUT.json      encodes a set of synthetic signals, writes every subframe's extended header
  lbr11.py show CORPUS NAME [A B]   one stream's headers, frames A..B
"""
import json, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as L
import lbr

RATE = 32000


def noise(n, seed):
    return np.random.default_rng(seed).standard_normal(n) * 3000


def delayed(x, d):
    return np.concatenate([np.zeros(d), x[:-d]]) if d else x


def lowpass(x, a):
    """One-pole low pass (a near 1: darker)."""
    y = np.zeros_like(x)
    acc = 0.0
    for i, v in enumerate(x):
        acc = a * acc + (1 - a) * v
        y[i] = acc
    return y


def signals(seconds=4):
    n = RATE * seconds
    m, n1, n2 = noise(n, 7), noise(n, 8), noise(n, 9)
    tt = np.arange(n) / RATE
    out = {}
    for a in (0, .1, .2, .3, .4, .5, .6, .7, .8, .9, 1):
        out['level%.1f' % a] = np.stack([m, a * m], 1)
        out['levelr%.1f' % a] = np.stack([a * m, m], 1)
    for d in (1, 2, 3, 4, 6, 8, 12, 16):
        out['delay%d' % d] = np.stack([m, delayed(m, d)], 1)
    for c in (.1, .2, .3, .5, .7, 1, 2, 4):
        out['coh%.1f' % c] = np.stack([m + c * n1, m + c * n2], 1)
    out['indep'] = np.stack([n1, n2], 1)
    out['anti'] = np.stack([m, -m], 1)
    out['dark'] = np.stack([m, lowpass(m, .9) * 3], 1)
    # changes in time: the level steps every half second
    steps = np.repeat(np.array([0, .3, .6, 1, .8, .5, .2, .1]), RATE // 2)[:n]
    out['steps'] = np.stack([m, steps * m], 1)
    out['ramp'] = np.stack([m, np.linspace(0, 1, n) * m], 1)
    out['tone'] = np.stack([6000 * np.sin(2 * np.pi * 1000 * tt), 6000 * np.sin(2 * np.pi * 1500 * tt)], 1)
    out['silence'] = np.zeros((n, 2))
    # clicks: short blocks
    clicks = np.zeros(n)
    clicks[::RATE // 3] = 20000
    out['clicks'] = np.stack([clicks + m / 10, clicks / 2 + m / 10], 1)
    out['bursts'] = np.stack([m * (np.sin(2 * np.pi * 1.5 * tt) > .5), n1 * (np.sin(2 * np.pi * 1.1 * tt) > .3)], 1)
    return {k: np.round(np.clip(v, -32000, 32000)).astype(np.int32) for k, v in out.items()}


def corpus(path):
    t = lbr.lbr_types()[0]
    res = {}
    for name, x in signals().items():
        pk = L.encode(t, x)
        rows = []
        for i, b, log in lbr.parsed(t, pk):
            if log is None:
                rows.append([i, None, None, None])
                continue
            for s in log:
                rows.append([i, s['off'], s['n'], s['ext']])
        res[name] = rows
        print(name, len(rows), flush=True)
    json.dump(res, open(path, 'w'))


def show(path, name, a=0, b=40):
    c = json.load(open(path))
    for i, off, n, e in c[name]:
        if a <= i < b:
            print('%3d %4s %4s %3s %s' % (i, off, n, len(e) if e else '-', e))


def main():
    cmd = sys.argv[1]
    if cmd == 'corpus':
        corpus(sys.argv[2])
    if cmd == 'show':
        show(sys.argv[2], sys.argv[3], *[int(v) for v in sys.argv[4:6]])


if __name__ == '__main__':
    main()
