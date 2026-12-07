# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walks the intra coded block pattern code and measures the intra scan orders through Windows' decoder.

The pattern: a string under test opens the frame's first macroblock; each of the 64 patterns is tried, every block in
it given one AC coefficient (a known code ending the block). The pattern the output shows is the string's, as the
first macroblock of a frame sees it (its luma bits are coded against a prediction, undone in coded_pattern below).

The scans: a run-0 code that doesn't end the block, repeated, each repeat filling the next position in scan order. With
AC prediction on, a block scans by the direction its DC is predicted from.

  python cbp_codes.py     writes data/cbp_intra.json and data/scans.json
"""
import itertools, json, os, sys, time
import numpy as np
import wmvlib as W, wmvlab as L, vc1model as M
import ac_codes as A

HERE = os.path.dirname(os.path.abspath(__file__))
AC = json.load(open(A.DATA))

def code_of(table, last, pos, level):
    for c, e in AC[table]['codes'].items():
        if e[0] == last and tuple(e[1]) == tuple(pos) and e[2] == level:
            return c
    raise KeyError((table, last, pos, level))

PQ = 3
SEL = 1  # the high motion tables, for luma and chroma alike
TY = code_of('hm_intra', 1, (1, 0), 1)
TC = next(c for c, e in AC['hm_inter']['codes'].items() if e[0] == 1 and e[2] == 1 and len(c) == min(
    len(k) for k, x in AC['hm_inter']['codes'].items() if x[0] == 1 and x[2] == 1))
TC_POS = tuple(AC['hm_inter']['codes'][TC][1])
READ = A.Block(3, True, [1024])
FLAT144 = 144

def mb_bits(prefix, pattern, acpred='0'):
    s = prefix + acpred
    for i in range(6):
        s += A.ZL if i < 4 else A.ZC
        if pattern >> (5 - i) & 1:
            s += (TY if i < 4 else TC) + '0'
    return s

def frame(bits, pad='0'):
    """The macroblock under test last in the frame: nothing after it depends on its pattern, and with no AC in those
    before it, it sees neighbours like a frame's first macroblock's."""
    f, fails = L.i_frame(A.ZMB * 3 + bits, pq=PQ, ac=SEL, ac2=SEL, pad=pad)
    return f

def blocks_of(f):
    y, u, v = f
    return [y[16:24, 16:24], y[16:24, 24:32], y[24:32, 16:24], y[24:32, 24:32], u[8:16, 8:16], v[8:16, 8:16]]

def shows(f, pattern):
    """Whether the frame is as this pattern says: its blocks one coefficient, all else flat."""
    if f is None:
        return False
    bl = blocks_of(f)
    for i in range(6):
        b = bl[i]
        if pattern >> (5 - i) & 1:
            r = READ.read(b)
            if not r or len(r) != 1:
                return False
        elif b.min() != FLAT144 or b.max() != FLAT144:
            return False
    y, u, v = f
    return y[:16].min() == FLAT144 and y[:16].max() == FLAT144 and y[16:, :16].min() == FLAT144 and y[16:, :16].max() == FLAT144

def coded_pattern(true):
    """The pattern as coded in the first macroblock of a frame (no neighbours): each luma bit against its prediction
    from the block to the left (a), above left (b) and above (c): c unless b = c, then a."""
    y = [true >> 5 & 1, true >> 4 & 1, true >> 3 & 1, true >> 2 & 1]
    p0 = 0                                           # a = b = c = 0
    p1 = y[0]                                        # a = y0, b = c = 0
    p2 = y[0]                                        # a = b = 0, c = y0
    p3 = y[2] if y[0] == y[1] else y[1]              # a = y2, b = y0, c = y1
    coded = [y[0] ^ p0, y[1] ^ p1, y[2] ^ p2, y[3] ^ p3]
    return coded[0] << 5 | coded[1] << 4 | coded[2] << 3 | coded[3] << 2 | (true & 3)

def walk_pattern():
    codes, tests, t0 = {}, 0, time.time()
    frontier = ['0', '1']
    while frontier:
        P = frontier.pop(0)
        hit = None
        for pattern in range(64):
            tests += 1
            f = frame(mb_bits(P, pattern))
            # (a string too short shows by what follows it: the last block runs into the padding)
            if shows(f, pattern) and shows(frame(mb_bits(P, pattern), '1'), pattern):
                hit = pattern
                break
        if hit is not None:
            codes[P] = hit
            print('  %s = %s (%d codes, %d tests, %.0f s)' % (P, format(hit, '06b'), len(codes), tests, time.time() - t0), flush=True)
            continue
        if len(P) < max([8] + [len(c) for c in codes]) + 2:
            frontier += [P + '0', P + '1']
    print('intra pattern: %d codes (%d distinct), longest %d, kraft %.6f, %d tests, %.0f s' % (
        len(codes), len(set(codes.values())), max(map(len, codes)), sum(2.0 ** -len(c) for c in codes), tests, time.time() - t0),
        flush=True)
    return codes

def measure_scan(block, acpred, y0=None):
    """The scan of block (0 first luma ... 3) with this AC prediction flag: the first position (a known code alone),
    then the new positions as coefficients are added in front of it. y0: the first block's DC code (with sign), when
    this block should predict from it."""
    run0 = code_of('hm_intra', 0, (1, 0), 1)
    # the coded pattern of this block alone
    inv = {v: k for k, v in CBP.items()}
    prefix = inv[1 << (5 - block)]
    reader = A.Block(3, True, [1024, 912])

    def read(ac):
        s = prefix + acpred
        for i in range(6):
            s += (y0 if i == 0 and y0 else A.ZL) if i < 4 else A.ZC
            if i == block:
                s += ac
        f = frame(s)
        return reader.read(blocks_of(f)[block]) if f is not None else None
    first = read(TY + '0')
    scan = []
    prev = set()
    for k in range(1, 63):
        r = read((run0 + '0') * k + TY + '0')
        if not r:
            break
        new = [p for p in r if p not in prev]
        scan.append(new)
        prev = set(r)
    return list(first)[0] if first else None, scan

CBP = {}
def main():
    global CBP
    path = os.path.join(HERE, 'data', 'cbp_intra.json')
    if 'scans' in sys.argv and os.path.exists(path):
        CBP = json.load(open(path))
    else:
        CBP = walk_pattern()
        json.dump(CBP, open(path, 'w'), indent=0)
    # (the first block's DC differing from the default makes the second block predict from it, on its left)
    y0 = next(c for c, v in A.D['luma0']['codes'].items() if v == 14) + '1'
    scans = {}
    for name, block, acpred, dc in (('normal', 0, '0', None), ('left', 1, '1', y0), ('top', 2, '1', y0), ('tie', 2, '1', None)):
        first, s = measure_scan(block, acpred, dc)
        scans[name] = [[list(p) for p in new] for new in s]
        scans[name + '_first'] = list(first)
        print(name, first, len(s), [new for new in s[:8]], flush=True)
    json.dump(scans, open(os.path.join(HERE, 'data', 'scans.json'), 'w'), indent=0)

if __name__ == '__main__':
    main()
