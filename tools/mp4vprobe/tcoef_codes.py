# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The intra coefficient (last, run, level) code table, measured by walking its code tree on Windows' decoder.

A bit string s, placed in block 0 of an intra macroblock (cbpy: block 0 only) after its DC, is
- a last code if s + sign decodes, the frame exact, the block one coefficient;
- a not-last code if s + sign + '01110' (last, position 1 after it... the known last code) decodes likewise;
- else, if shorter than 13 bits, a prefix of longer codes.
Each code's run and level are read from the block's pixels: the best of every position and level, which must
fit to within 1 (Windows' inverse DCT isn't the exact one). The escape prefix is checked in its fixed-length form
and not walked into.

Writes data/tcoef_intra.json: [[code, last, run, level], ...] and the escape prefix."""
import json, os, sys
import numpy as np
import ifr

QP = 8
CBPY_BLOCK0 = '00010'
L1 = '01110'
BASE = ifr.run(None, cbpy_code='0011', blocks={})
here = os.path.dirname(os.path.abspath(__file__))

# Every single-coefficient block and every pair (a coefficient, then level +1 at the next position)
BASIS = {}


def model(coefs):
    key = tuple(coefs)
    if key not in BASIS:
        BASIS[key] = ifr.block_of(coefs, QP)
    return BASIS[key]


def identify(block, pair):
    """(position, level) of the first coefficient that fits, its error; pair: a +1 follows at the next position."""
    best = (1e9, None, None)
    for pos in range(1, 64 - pair):
        for lev in list(range(1, 40)) + list(range(-1, -40, -1)):
            coefs = [(pos, lev)] + ([(pos + 1, 1)] if pair else [])
            e = np.abs(model(coefs) - block).max()
            if e < best[0]:
                best = (e, pos, lev)
            if e == 0:
                return best
    return best


def decoded(bits):
    f = ifr.run(None, qp=QP, cbpy_code=CBPY_BLOCK0, blocks={0: bits})
    if f is None:
        return None
    y = f[0].astype(int)
    rest = y.copy()
    rest[:8, :8] = BASE[0][:8, :8]
    if not ((rest == BASE[0]).all() and (f[1] == BASE[1]).all() and (f[2] == BASE[2]).all()):
        return None
    return y[:8, :8]


def try_code(s):
    """('last' or 'more', run, level) if s is a code, else None."""
    for last, tail in ((1, '0'), (0, '0' + L1)):
        blk = decoded(s + tail)
        if blk is None:
            continue
        e, pos, lev = identify(blk, not last)
        if e <= 1 and lev > 0:
            return last, pos - 1, lev
        print('  %s%s decodes but fits nothing (best error %s at %s, %s)' % (s, tail, e, pos, lev))
    return None


def escape3(s):
    """Whether s is the escape prefix: s + '11' + last 1, run 2, marker, level 5 (12 bits), marker."""
    bits = s + '11' + '1' + format(2, '06b') + '1' + format(5, '012b') + '1'
    blk = decoded(bits)
    return blk is not None and identify(blk, False)[1:] == (3, 5)


codes, escape, stack = [], None, ['0', '1']
while stack:
    s = stack.pop(0)
    r = try_code(s)
    if r:
        codes.append([s, *r])
        continue
    if escape is None and escape3(s):
        escape = s
        print('escape prefix %s' % s)
        continue
    if len(s) < 13:
        stack += [s + '0', s + '1']
kraft = sum(2.0 ** -len(c[0]) for c in codes) + (2.0 ** -len(escape) if escape else 0)
print('%d codes, escape %s, Kraft sum %.6f' % (len(codes), escape, kraft))
for last in (0, 1):
    for c in sorted((c for c in codes if c[1] == last), key=lambda c: (c[2], c[3])):
        print('  last %d run %2d level %2d  %s' % (c[1], c[2], c[3], c[0]))
os.makedirs(os.path.join(here, 'data'), exist_ok=True)
json.dump({'codes': codes, 'escape': escape}, open(os.path.join(here, 'data', 'tcoef_intra.json'), 'w'), indent=0)
