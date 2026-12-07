# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walks WMV 7's key-frame macroblock pattern codes (which of the 6 blocks have AC) through Windows' decoder: a
hand-built 16x16 key frame's one macroblock holds the string under test, then AC prediction 0, then each block's DC
zero followed, where the pattern says so, by a known code ending the block (luma table 0's 1010, chroma table 0's
11, each with sign 0). Each of the 64 patterns is tried; the one whose blocks, and only those, change is the
code's. That is the macroblock's actual pattern: the luma bits are predicted from the blocks before (block_pred.py
measures how), and a frame of one macroblock keeps other macroblocks' patterns out of it (a 32x32 frame's next
macroblocks would read their zero codes differently after a coded block 1, 2 or 3).

  python mb_i_codes.py      writes data/mb_i_codes.json
"""
import json, os, time
import numpy as np
import w8lib as L, w7lab as K

AC = json.load(open(os.path.join(L.DATA, 'ac_codes.json')))
# Two sets of known codes ending a block (sign bit included): a pattern must show the same with both
ENDS = [('1010' + '0', '11' + '0')]
_l2 = sorted((c for c, e in AC['intra_luma0']['codes'].items() if e[0] == 1 and c != '1010'), key=len)[0]
_c2 = sorted((c for c, e in AC['intra_chroma0']['codes'].items() if e[0] == 1 and c != '11'), key=len)[0]
ENDS.append((_l2 + '1', _c2 + '1'))
BLOCKS = [(0, 0, 0), (0, 0, 8), (0, 8, 0), (0, 8, 8), (1, 0, 0), (2, 0, 0)]
tests = 0


def frame(P, pattern, pad='0', ends=0):
    global tests
    tests += 1
    lt, ct = ENDS[ends]
    mb = P + '0'
    for i in range(6):
        mb += '1' if i < 4 else '00'
        if pattern >> (5 - i) & 1:
            mb += lt if i < 4 else ct
    f, _ = K.i_frame(mb, pad=pad, w=16, h=16, q=6, kbit=40, slice_code=23, rl=0, rl_chroma=0)
    return f


def shows(f, pattern):
    if f is None:
        return False
    planes = [p.astype(int).copy() for p in f]
    for i, (c, y, x) in enumerate(BLOCKS):
        changed = (planes[c][y:y + 8, x:x + 8] != 128).any()
        if changed != bool(pattern >> (5 - i) & 1):
            return False
        planes[c][y:y + 8, x:x + 8] = 128
    return all((p == 128).all() for p in planes)


def main():
    t0 = time.time()
    codes = {}
    frontier = ['0', '1']
    while frontier:
        P = frontier.pop(0)
        # (both paddings: a split that reads into the padding after the one macroblock would otherwise pass; and the
        # second set of block endings, and only one pattern, against chance parses of a string too short)
        hits = [pat for pat in range(64) if shows(frame(P, pat), pat) and shows(frame(P, pat, '1'), pat)
                and shows(frame(P, pat, '0', 1), pat)]
        hit = hits[0] if len(hits) == 1 else None
        if hit is not None:
            codes[P] = hit
            continue
        if len(P) < max([10] + [len(c) for c in codes]) + 3:
            frontier += [P + '0', P + '1']
    kraft = sum(2.0 ** -len(c) for c in codes)
    print('%d codes, %d distinct patterns, longest %d, kraft %.6f, %d tests, %.0f s' % (
        len(codes), len(set(codes.values())), max(map(len, codes)), kraft, tests, time.time() - t0))
    for c, p in sorted(codes.items(), key=lambda kv: kv[1]):
        if p in (0, 32, 2, 63):
            print('  pattern %s: %s' % (format(p, '06b'), c))
    json.dump({c: p for c, p in codes.items()}, open(os.path.join(L.DATA, 'mb_i_codes_actual.json'), 'w'), indent=0)


if __name__ == '__main__':
    main()
