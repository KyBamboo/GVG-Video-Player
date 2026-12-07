# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walks WMV 7's predicted-frame macroblock codes (intra or inter, and the coded pattern) through Windows' decoder: on
a known textured key frame, one interior macroblock not skipped holds the string under test, read two ways:
  inter: the vector code of (0, 0) (table 0, data/mv_codes.json), then each coded block one known code ending it
         (inter blocks hypothesised to use the chroma intra tables: table 0's 11, sign 0; the first place is the
         DC's);
  intra: AC prediction 0, each block's DC zero code (luma 1, chroma 00) and for coded blocks a known code ending it
         (luma intra table 0's 1010, chroma intra table 0's 11).
For each of the 64 patterns, the blocks it names must differ from the macroblock without them (the displaced
reference, or flat 128), and the others not; with both paddings, and one pattern only.

  python mb_p_codes.py      writes data/mb_p_codes.json ({code: [intra, pattern]})
"""
import json, os, time
import numpy as np
import w8lib as L, w7model as M
import w7p as P
import idct_fit as F

MV0 = next(c for c, v in json.load(open(os.path.join(L.DATA, 'mv_codes.json')))['0']['codes'].items() if v == [0, 0])
BLOCKS = [(0, 0, 0), (0, 0, 8), (0, 8, 0), (0, 8, 8), (1, 0, 0), (2, 0, 0)]


def bits(S, intra, pattern):
    if intra:
        s = S + '0'
        for i in range(6):
            s += '1' if i < 4 else '00'
            if pattern >> (5 - i) & 1:
                s += ('1010' if i < 4 else '11') + '0'
        return s
    s = S + MV0
    for i in range(6):
        if pattern >> (5 - i) & 1:
            s += '11' + '0'
    return s


def base_mb(ref, k, intra):
    """The macroblock's planes without coded blocks: flat 128 (intra, default DC predictors) or the reference's own
    (inter, vector 0)."""
    mbx, mby = k % ref.mbw, k // ref.mbw
    if intra:
        return [np.full((16, 16), 128), np.full((8, 8), 128), np.full((8, 8), 128)]
    return [ref.planes[0][mby * 16:mby * 16 + 16, mbx * 16:mbx * 16 + 16],
            ref.planes[1][mby * 8:mby * 8 + 8, mbx * 8:mbx * 8 + 8], ref.planes[2][mby * 8:mby * 8 + 8, mbx * 8:mbx * 8 + 8]]


def coded_block(q, intra, base_block):
    """What a coded block must be, exactly: inter, the reference plus the one coefficient's DC (level 1: (2q +
    ((q - 1) | 1) + 4) >> 3 everywhere); intra, the default DC (level (1024 + s/2) / s times s) plus level 1 at (1, 0)
    (luma intra table 0's 1010 and chroma intra table 0's 11 are both run 0, level 1, last)."""
    v = 2 * q + ((q - 1) | 1)
    c = np.zeros((8, 8), np.int64)
    if intra:
        c[0, 0] = M.dc_pred0(q) * M.dc_scale(q)
        c[1, 0] = v
        return np.clip(F.mpeg2_ref(c), 0, 255)
    c[0, 0] = v
    return np.clip(base_block + F.mpeg2_ref(c), 0, 255)


def shows(ref, f, k, intra, pattern, q=4):
    if f is None:
        return False
    mbx, mby = k % ref.mbw, k // ref.mbw
    base = base_mb(ref, k, intra)
    for i in range(3):
        rest = f[i].astype(int).copy()
        s = 16 if i == 0 else 8
        rest[mby * s:mby * s + s, mbx * s:mbx * s + s] = ref.planes[i][mby * s:mby * s + s, mbx * s:mbx * s + s]
        if (rest != ref.planes[i]).any():
            return False
    got = [f[i][mby * (16 if i == 0 else 8):, mbx * (16 if i == 0 else 8):][:16 if i == 0 else 8, :16 if i == 0 else 8].astype(int)
           for i in range(3)]
    for j, (c, y, x) in enumerate(BLOCKS):
        b = base[c][y:y + 8, x:x + 8]
        want = coded_block(q, intra, b) if pattern >> (5 - j) & 1 else b
        if (got[c][y:y + 8, x:x + 8] != want).any():
            return False
    return True


def main():
    t0 = time.time()
    # (a key-frame bit rate of 300: above 128 intra macroblocks in predicted frames have no inter-intra
    # prediction code, p_intra_try.py; the predicted frame's header then has the per-macroblock flag, 0)
    ref = P.Ref(3, 3, seed=1, kbit=300)  # (small, for speed: the centre macroblock)
    k = 4
    codes = {}
    frontier = ['0', '1']
    while frontier:
        S = frontier.pop(0)
        hits = []
        for intra in (0, 1):
            for pat in range(64):
                if shows(ref, ref.one(k, bits(S, intra, pat)), k, intra, pat) and \
                        shows(ref, ref.one(k, bits(S, intra, pat), '1'), k, intra, pat):
                    hits.append((intra, pat))
                    if len(hits) > 1:
                        break
            if len(hits) > 1:
                break
        if len(hits) == 1:
            codes[S] = list(hits[0])
            print('  %-14s %s %s' % (S, 'intra' if hits[0][0] else 'inter', format(hits[0][1], '06b')), flush=True)
            continue
        if len(hits) > 1:
            print('  %-14s ambiguous %s' % (S, hits), flush=True)
        if len(S) < max([10] + [len(c) for c in codes]) + 3:
            frontier += [S + '0', S + '1']
        elif len(S) == max([10] + [len(c) for c in codes]) + 3:
            print('  %-14s left open' % S, flush=True)
    kraft = sum(2.0 ** -len(c) for c in codes)
    vals = [tuple(v) for v in codes.values()]
    print('%d codes (%d intra, %d inter; %d distinct), longest %d, kraft %.6f, %d tests, %.0f s' % (
        len(codes), sum(v[0] for v in vals), sum(1 - v[0] for v in vals), len(set(vals)), max(map(len, codes)), kraft,
        ref.tests, time.time() - t0))
    json.dump(codes, open(os.path.join(L.DATA, 'mb_p_codes.json'), 'w'), indent=0)


if __name__ == '__main__':
    main()
