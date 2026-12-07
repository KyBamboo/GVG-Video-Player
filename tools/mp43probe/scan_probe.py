# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The intra scan of MPEG-4 v3 key frames without AC prediction, place by place: a block whose one coefficient (or a
known one and then it) sits at scan place p, decoded by Windows, and the coefficient found again by a forward DCT of
the picture. It came out as the zigzag. (The scans AC prediction implies were settled on random frames instead:
m3key.py.)
    py -3.11 scan_probe.py"""
import sys, json, random
import numpy as np
import m3lib as M3, m3key as K3
import w7lab as K, w7model as M

KD = np.array([[np.sqrt(0.5) if u == 0 else 1.0 for u in range(8)]]) * np.cos(np.outer(2 * np.arange(8) + 1, np.arange(8)) * np.pi / 16)
Q = 8


def fdct(x):
    return KD.T @ x @ KD / 4


def windows_block(events_bits):
    """Block 0 of the second macroblock of a 2x1 frame coded with these bits: the (v, u) places of its coefficients."""
    rng = random.Random(5)
    m = K3.Model3(2, 1, Q, rng, coded_odds=0.0, acpred_odds=0.0, rl=1, rl_chroma=1, max_codes=1)
    n = {'k': 0}
    orig = m.block

    def blk(pl, bx, by, a, orig=orig, m=m, n=n):
        m.coded_odds = 1.0 if n['k'] == 6 else 0.0  # (the second macroblock's first block)
        n['k'] += 1
        return orig(pl, bx, by, a)
    m.block = blk
    m.tables['luma']._block = lambda *a: (events_bits, {(0, 1): 1})
    bits = m.frame_bits()
    fr, f, rd = M3.decode([K.L.to_bytes(M3.i_header(q=Q, rl=1, rl_chroma=1) + bits)], 32, 16)
    b = fr[0][0][0:8, 16:24].astype(float)
    c = np.round(fdct(b - b.mean())).astype(int)
    c[0, 0] = 0
    return [(int(v), int(u)) for v, u in zip(*np.nonzero(np.abs(c) > 10))]


def scan():
    codes = M.RandomBlocks('intra_luma1', random.Random(1)).codes
    last1 = {run: code for code, last, run, level in codes if last == 1 and level == 1}
    more = {run: code for code, last, run, level in codes if last == 0 and level == 1}
    out = {0: (0, 0)}
    for p in range(1, 64):
        r = p - 1
        if r in last1:
            got = windows_block(last1[r] + '0')
        else:
            k = max(x for x in more if x + 1 < p and (p - x - 2) in last1)
            got = windows_block(more[k] + '0' + last1[p - k - 2] + '0')
            got = [g for g in got if g != out[k + 1]]
        out[p] = got[0] if len(got) == 1 else None
    return [out[p] for p in range(64)]


if __name__ == '__main__':
    found = scan()
    print(found)
    print('the zigzag' if found == K3.ZIGZAG else 'NOT the zigzag')
