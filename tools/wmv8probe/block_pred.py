# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Tests the luma pattern prediction rule on key frames of 2x2 macroblocks with random patterns. Rule under test: a
luma block's bit in the code is its own coded flag XOR a prediction from its left (a), top-left (b) and top (c)
neighbours' coded flags (0 outside the picture): c if b != c, else a. mb_i_codes_actual.json holds each code's
pattern in a lone macroblock, so the code's own bits follow from the rule; the frame is built with the codes the
rule asks for, each coded block one known coefficient (luma 1010 0, chroma 11 0), and must change exactly those
blocks.

  python block_pred.py [TRIALS]
"""
import json, os, random, sys
import w8lib as L, w7lab as K

ACT = json.load(open(os.path.join(L.DATA, 'mb_i_codes_actual.json')))
LT, CT = '1010' + '0', '11' + '0'
MBW, MBH = 2, 2


def pred(flags, bx, by):
    """flags: {(bx, by): coded} over the luma block grid."""
    a = flags.get((bx - 1, by), 0)
    b = flags.get((bx - 1, by - 1), 0)
    c = flags.get((bx, by - 1), 0)
    return c if b != c else a


def own_of(actual, flags, mbx, mby):
    """The code's own pattern bits for a macroblock's actual pattern, given the flags decoded before it."""
    own = 0
    for i in range(6):
        bit = actual >> (5 - i) & 1
        if i < 4:
            bx, by = 2 * mbx + (i & 1), 2 * mby + (i >> 1)
            bit ^= pred(flags, bx, by)
            flags[(bx, by)] = actual >> (5 - i) & 1
        own |= bit << (5 - i)
    return own


# the code of each own pattern: in a lone macroblock the prediction comes from the macroblock's own blocks
CODE = {}
for code, actual in ACT.items():
    CODE[own_of(actual, {}, 0, 0)] = code


def trial(rng):
    patterns = [rng.randrange(64) for _ in range(MBW * MBH)]
    flags, bits = {}, ''
    for k, actual in enumerate(patterns):
        mbx, mby = k % MBW, k // MBW
        bits += CODE[own_of(actual, flags, mbx, mby)] + '0'
        for i in range(6):
            bits += '1' if i < 4 else '00'
            if actual >> (5 - i) & 1:
                bits += LT if i < 4 else CT
    f, _ = K.i_frame(bits, w=32, h=32, q=6, kbit=40, slice_code=23)
    if f is None:
        return patterns, 'broken'
    for k, actual in enumerate(patterns):
        mbx, mby = k % MBW, k // MBW
        for i in range(6):
            if i < 4:
                p, y, x = f[0], mby * 16 + (i >> 1) * 8, mbx * 16 + (i & 1) * 8
            else:
                p, y, x = f[i - 3], mby * 8, mbx * 8
            if bool((p[y:y + 8, x:x + 8] != 128).any()) != bool(actual >> (5 - i) & 1):
                return patterns, 'macroblock %d block %d wrong' % (k, i)
    return patterns, None


rng = random.Random(1)
n = int(sys.argv[1]) if len(sys.argv) > 1 else 300
bad = 0
for t in range(n):
    patterns, err = trial(rng)
    if err:
        bad += 1
        if bad <= 5:
            print('patterns %s: %s' % ([format(p, '06b') for p in patterns], err))
print('%d of %d frames as the rule says' % (n - bad, n))
if not bad:
    json.dump({c: own for own, c in CODE.items()}, open(os.path.join(L.DATA, 'mb_i_codes.json'), 'w'), indent=0)
    print('data/mb_i_codes.json: each code and its own pattern (before prediction)')
