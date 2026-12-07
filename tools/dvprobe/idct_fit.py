# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Fit Windows' DV inverse transform: blocks of weighted coefficients (dequantised, wrapped to 10 bits) and Windows'
pixels, collected once (data/idct.npz), then families of fixed-point separable transforms tried offline.

The transform with the weighting undone is separable: P = B F' A^T + 128 with F' the weighted coefficients, the DC
doubled (its weight is 1/4, not w(0)^2 / 2), A[x][h] = cos(h (2x + 1) pi / 16) / (sqrt 2 w(h)) (1/2 for h = 0), and B
the same for 8-8 blocks; for 2-4-8 blocks B[2z(+1)][u] = cos(u (2z + 1) pi / 8) / (sqrt 2 w(2u)) (1/2 for u = 0) and
B[y][u + 4] the same, negated on odd rows.

    py -3.11 idct_fit.py [--collect N]"""
import math, os, random, sys
import numpy as np
import dvac as A

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, 'data', 'idct.npz')


def mat_h():
    m = np.zeros((8, 8))
    for x in range(8):
        for h in range(8):
            m[x, h] = 0.5 if h == 0 else math.cos(h * (2 * x + 1) * math.pi / 16) / (math.sqrt(2) * A.W8[h])
    return m


def mat_v(mode):
    if mode == 0:
        return mat_h()
    m = np.zeros((8, 8))
    for y in range(8):
        z, odd = divmod(y, 2)
        for u in range(4):
            c = 0.5 if u == 0 else math.cos(u * (2 * z + 1) * math.pi / 8) / (math.sqrt(2) * A.W8[2 * u])
            m[y, u] = c
            m[y, u + 4] = -c if odd else c
    return m


def exact(F, mode):
    """F (n, 8, 8) [v][h] weighted (DC as coded): doubles, before rounding."""
    Fp = F.astype(float).copy()
    Fp[:, 0, 0] *= 2
    return np.einsum('yv,nvh,xh->nyx', mat_v(mode), Fp, mat_h()) + 128


def collect(n, seed):
    import dvlib as D, dvmodel as M, ac_probe as P
    rng = random.Random(seed)
    Fs, outs, modes = [], [], []
    while len(Fs) < n:
        data, want = {}, {}
        for s in range(10):
            for k in range(135):
                i, j, kk = M.cm_of(False, s, k)
                x, y, kind = M.mb_place_ntsc(i, j, kk)
                ys, _ = M.blocks_of_mb(False, x, y, kind)
                qno = rng.randrange(16)
                bl = []
                for b in range(4):
                    while True:
                        lv, mode, cls, bits = P.random_block(rng, rng.randrange(1, 9), 112)
                        F = A.dequant(lv, qno, cls, mode)
                        ac = F.copy(); ac[0, 0] = 0
                        if np.abs(ac).max() > 511:
                            continue
                        e = exact(F[None], mode)[0]
                        if e.min() >= 1 and e.max() <= 254:
                            break
                    bl.append(bits)
                    want[ys[b]] = (F, mode)
                bl += [D.dc_block(0)] * 2
                data[(s, k)] = D.areas(bl, qno=qno)
        got = D.decode([D.frame(False, lambda s, k: data[(s, k)])], False)[0][0].astype(int)
        for (bx, by), (F, mode) in want.items():
            Fs.append(F.astype(np.int64))
            modes.append(mode)
            outs.append(got[by:by + 8, bx:bx + 8])
    os.makedirs(os.path.dirname(DATA), exist_ok=True)
    np.savez(DATA, F=np.array(Fs), out=np.array(outs), mode=np.array(modes))


def candidate(F, mode, kr, sr, kc, cols_first, rnd_mid, rnd_end):
    """Integer rows (horizontal, kr-bit constants) and columns (kc-bit), >> sr between, the rest at the end;
    rnd_mid / rnd_end: add half before those shifts (else floor)."""
    Ah = np.round(mat_h() * (1 << kr)).astype(np.int64)
    Bv = np.round(mat_v(mode) * (1 << kc)).astype(np.int64)
    Fp = F.copy()
    Fp[:, 0, 0] *= 2
    if cols_first:
        t = np.einsum('yv,nvh->nyh', Bv, Fp)
        if sr:
            t = (t + (((1 << sr) >> 1) if rnd_mid else 0)) >> sr
        o = np.einsum('xh,nyh->nyx', Ah, t)
    else:
        t = np.einsum('xh,nvh->nvx', Ah, Fp)
        if sr:
            t = (t + (((1 << sr) >> 1) if rnd_mid else 0)) >> sr
        o = np.einsum('yv,nvx->nyx', Bv, t)
    s = kr + kc - sr
    o = (o + ((1 << (s - 1)) if rnd_end else 0)) >> s
    return np.clip(o + 128, 0, 255)


def main():
    if not os.path.exists(DATA) or '--collect' in sys.argv:
        collect(int(sys.argv[sys.argv.index('--collect') + 1]) if '--collect' in sys.argv else 5000, 21)
    d = np.load(DATA)
    F, out, modes = d['F'].astype(np.int64), d['out'], d['mode']
    for mode in (0, 1):
        sel = modes == mode
        Fm, om = F[sel], out[sel]
        e = exact(Fm, mode)
        print('mode %d: %d blocks; exact rounded %d same, floored %d same' % (
            mode, len(Fm), int((np.floor(e + 0.5) == om).all(axis=(1, 2)).sum()),
            int((np.floor(e) == om).all(axis=(1, 2)).sum())))
        results = []
        for kr in range(6, 16):
            for kc in range(6, 16):
                for sr in range(0, kr + kc - 1):
                    for cf in (False, True):
                        for rm in (False, True):
                            if not sr and rm:
                                continue
                            for re_ in (False, True):
                                o = candidate(Fm, mode, kr, sr, kc, cf, rm, re_)
                                bad = int((o != om).any(axis=(1, 2)).sum())
                                results.append((bad, kr, sr, kc, cf, rm, re_))
        results.sort()
        for r in results[:8]:
            print('  blocks off %4d  row bits %2d  shift %2d  column bits %2d  %s, mid %s, end %s' % (
                r[0], r[1], r[2], r[3], 'columns first' if r[4] else 'rows first', 'round' if r[5] else 'floor',
                'round' if r[6] else 'floor'))


if __name__ == '__main__':
    main()
