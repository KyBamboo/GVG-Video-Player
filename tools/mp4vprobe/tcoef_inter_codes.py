# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The inter coefficient (last, run, level) code table, walked in P frames.

Reference: flat 128. Macroblock 0: inter, zero vector, cbpy '1011' (inter: block 0 only, the complement of the
intra meaning), block 0 holds the candidate. Macroblock 1 follows coded the same way with a known last
coefficient in block 0 (context A) or block 3 (context B: other bits after the candidate); the rest are skipped.
A candidate is a code if in both contexts the frame decodes exact and block 0 of macroblock 0 is one coefficient
(last) or that coefficient then the known last one at the next position (not last), the same in both.
Inter coefficients start at position 0 (the DC is coded with them); H.263 dequantisation."""
import itertools, json, os, sys
import numpy as np
from mp4vlib import Vol
import pfr, ifr

QP = 8
W, H = 64, 32
v = Vol(W, H)
FLAT = (np.full((H // 8, W // 8), 128), np.full((H // 16, W // 16), 128), np.full((H // 16, W // 16), 128))
CBPY = {0: '1011', 3: '0111'}  # inter, one block: block 0 (intra 7), block 3 (intra 14 '0110'? see below)
L1 = '01110'  # thought (last 1, run 0, level +1), as in the intra table
here = os.path.dirname(os.path.abspath(__file__))


def residual(coefs):
    F = np.zeros(64)
    for pos, lev in coefs:
        F[ifr.ZIGZAG[pos]] = ifr.dequant(lev, QP)
    return np.clip(128 + np.floor(ifr.idct_float(F.reshape(8, 8)) + 0.5), 0, 255)


MODEL = {}


def model(coefs):
    k = tuple(coefs)
    if k not in MODEL:
        MODEL[k] = residual(coefs)
    return MODEL[k]


def run(bits0, ctx):
    def write(p):
        p.put(0, 1); p.code('1'); p.code(CBPY[0]); p.code('1'); p.code('1')
        p.code(bits0)
        p.put(0, 1); p.code('1'); p.code(CBPY[ctx]); p.code('1'); p.code('1')
        p.code(L1)
        for _ in range((W // 16) * (H // 16) - 2):
            p.put(1, 1)
    out = pfr.run(v, FLAT, write, qp=QP)
    if out is None:
        return None
    y = out[0]
    want_mb1 = np.full((16, 16), 128.0)
    r, c = (0, 0) if ctx == 0 else (8, 8)
    want_mb1[r:r + 8, c:c + 8] = model([(0, 1)])
    rest = y.copy()
    rest[:8, :8] = 128
    rest[:16, 16:32] = np.where(True, rest[:16, 16:32], 0)
    if not (np.abs(y[:16, 16:32] - want_mb1) <= 1).all():
        return None
    rest[:16, 16:32] = 128
    if not ((rest == 128).all() and (out[1] == 128).all() and (out[2] == 128).all()):
        return None
    return y[:8, :8]


def identify(block, pair):
    best = (1e9, None, None)
    for pos in range(0, 64 - pair):
        for lev in list(range(1, 40)) + list(range(-1, -40, -1)):
            e = np.abs(model([(pos, lev)] + ([(pos + 1, 1)] if pair else [])) - block).max()
            if e < best[0]:
                best = (e, pos, lev)
            if e == 0:
                return best
    return best


def try_code(s):
    for last, tail in ((1, '0'), (0, '0' + L1)):
        got = []
        for ctx in (0, 3):
            blk = run(s + tail, ctx)
            if blk is None:
                break
            e, pos, lev = identify(blk, not last)
            if e > 1 or lev <= 0:
                break
            got.append((pos, lev))
        if len(got) == 2 and got[0] == got[1]:
            return last, got[0][0], got[0][1]
    return None


def main():
    # the cbpy complement for block 3 alone: intra code for 15 - 1 = 14 is '0110'
    CBPY[3] = '0110'
    if run(L1, 0) is None or run(L1, 3) is None:
        sys.exit('the bootstrap failed: %s as a last code, or the cbpy codes' % L1)
    codes, escape, stack = [], None, ['0', '1']
    while stack:
        s = stack.pop(0)
        r = try_code(s)
        if r:
            codes.append([s, *r])
            continue
        if escape is None and len(s) == 7:
            # the escape's fixed-length form: last 1, run 2, level 5
            ok = all(run(s + '11' + '1' + format(2, '06b') + '1' + format(5, '012b') + '1', ctx) is not None
                     for ctx in (0, 3))
            if ok:
                escape = s
                continue
        if len(s) < 13:
            stack += [s + '0', s + '1']
    kraft = sum(2.0 ** -len(c[0]) for c in codes) + (2.0 ** -len(escape) if escape else 0)
    print('%d codes, escape %s, Kraft %.6f' % (len(codes), escape, kraft))
    for last in (0, 1):
        for c in sorted((c for c in codes if c[1] == last), key=lambda c: (c[2], c[3])):
            print('  last %d run %2d level %2d  %s' % (c[1], c[2], c[3], c[0]))
    json.dump({'codes': codes, 'escape': escape}, open(os.path.join(here, 'data', 'tcoef_inter.json'), 'w'), indent=0)


if __name__ == '__main__':
    main()
