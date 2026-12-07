# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Fit Windows' inverse DCT: collect blocks (coefficients after mismatch control, Windows' pixels) once, then try
families of fixed-point separable IDCTs offline.

Family: rows r = (sum C_k[x][u] F[u] + round) >> sr, with C_k the IDCT matrix (C(u)/2 cos) scaled by 2^k and
rounded; then columns likewise with C_m and the final shift, round half up, clip. Pass orders rows-first and
columns-first both."""
import os, sys
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, 'data', 'idct_blocks.npz')


def collect(n, seed):
    import ifr, idct_probe as P
    rng = np.random.default_rng(seed)
    Fs, outs = [], []
    while len(Fs) < n:
        k = int(rng.integers(1, 16))
        pos = sorted(rng.choice(np.arange(1, 64), k, replace=False))
        coefs = [(int(p), int(rng.integers(-300, 301)) or 1) for p in pos]
        f = ifr.run(None, qp=1, cbpy_code='00010', blocks={0: P.T.block(coefs)}, vol=P.VOL)
        if f is None:
            continue
        Fs.append(P.coefficients(coefs, True))
        outs.append(f[0][:8, :8].astype(int))
    np.savez(DATA, F=np.array(Fs), out=np.array(outs))


def matrix(bits):
    c = np.array([np.sqrt(0.5) if u == 0 else 1.0 for u in range(8)])
    m = np.cos(np.outer(2 * np.arange(8) + 1, np.arange(8)) * np.pi / 16) * c / 2  # [x, u]
    return np.round(m * (1 << bits)).astype(np.int64)


def candidate(F, kr, sr, kc, cols_first=False):
    """F: (n, 8, 8) [v, u]. Rows (horizontal) with kr-bit constants, >> sr; columns with kc-bit constants;
    the remaining shift at the end."""
    A, B = matrix(kr), matrix(kc)
    if cols_first:
        t = np.einsum('yv,nvu->nyu', A, F)  # columns first
        t = (t + ((1 << sr) >> 1)) >> sr if sr else t
        o = np.einsum('xu,nyu->nyx', B, t)
    else:
        t = np.einsum('xu,nvu->nvx', A, F)
        t = (t + ((1 << sr) >> 1)) >> sr if sr else t
        o = np.einsum('yv,nvx->nyx', B, t)
    s = kr + kc - sr
    o = (o + (1 << (s - 1))) >> s
    return np.clip(o, 0, 255)


def main():
    if not os.path.exists(DATA) or '--collect' in sys.argv:
        collect(int(sys.argv[sys.argv.index('--collect') + 1]) if '--collect' in sys.argv else 600, 21)
    d = np.load(DATA)
    F, out = d['F'].astype(np.int64), d['out']
    print('%d blocks' % len(F))
    results = []
    for kr in range(8, 17):
        for kc in range(8, 17):
            for sr in range(0, kr + kc - 1):
                for cf in (False, True):
                    o = candidate(F, kr, sr, kc, cf)
                    bad = int((o != out).any(axis=(1, 2)).sum())
                    results.append((bad, kr, sr, kc, cf))
    results.sort()
    for r in results[:12]:
        print('blocks off %4d  row bits %2d  shift %2d  column bits %2d  %s' % (r[0], r[1], r[2], r[3],
                                                                                'columns first' if r[4] else 'rows first'))


if __name__ == '__main__':
    main()
