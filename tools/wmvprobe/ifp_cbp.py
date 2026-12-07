# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walks the coded block pattern codes of interlaced frame P pictures (ICBPTAB 0-7) through Windows' decoder, in an
intra macroblock: its mode code (10111 with MBMODETAB 0, 4MVSWITCH 0), FIELDTX 0, the has-coefficients bit 1, the
string under test, AC prediction 0, then each block's DC of 0 and, in the blocks a pattern names, one AC coefficient.
Each of the 63 patterns is tried; the string is the code of the one whose blocks, and only those, show a coefficient.

  python ifp_cbp.py [TABLE ...]     writes data/icbp_codes.json
"""
import json, os, sys, time
import numpy as np
import ifp as F, ifp_mode as Mo, ilab as I, iscan as S, cbp_codes as CB

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, 'data', 'icbp_codes.json')
INTRA = '10111'
pos0 = tuple(S.T.scan_from(json.load(open(os.path.join(HERE, 'data', 'scans.json')))['normal'],
                           tuple(json.load(open(os.path.join(HERE, 'data', 'scans.json')))['normal_first']))[1])
AY = CB.code_of('hr_intra', 1, pos0, 1) + '0'
AC_ = CB.code_of('hr_inter', 1, pos0, 1) + '0'

def blocks(p):
    s = ''
    for i in range(6):
        s += I.ZL if i < 4 else I.ZC
        if p >> (5 - i) & 1:
            s += AY if i < 4 else AC_
    return s

def blocks_of(f):
    y = F.mb_of(f, Mo.LX, Mo.LY)
    bl = [y[(b >> 1) * 8:(b >> 1) * 8 + 8, (b & 1) * 8:(b & 1) * 8 + 8] for b in range(4)]
    return bl + [f[c][Mo.LY * 8:Mo.LY * 8 + 8, Mo.LX * 8:Mo.LX * 8 + 8].astype(np.int64) for c in (1, 2)]

REF = None

def shown(f):
    """The pattern of blocks that are the coefficient's block (REF, from the all-coded pattern 63 of table 0, code 1),
    the others flat 128; None if broken or anything else."""
    if F.broken(f):
        return None
    p = 0
    for i, b in enumerate(blocks_of(f)):
        if REF is not None and np.array_equal(b, REF[i]):
            p |= 1 << (5 - i)
        elif not (b.min() == b.max() == 128):
            return None
    return p

def _ref():
    f = Mo.last(INTRA + '0' + '1' + '1' + '0' + blocks(63), four=0, mbmodetab=0, cbptab=0)
    return blocks_of(f)

REF = _ref()

def code_of(q, tab):
    for p in range(1, 64):
        ok = True
        for pad in '01':
            f = Mo.last(INTRA + '0' + '1' + q + '0' + blocks(p), pad=pad, four=0, mbmodetab=0, cbptab=tab)
            if shown(f) != p:
                ok = False
                break
        if ok:
            return p
    return None

def walk(tab, maxlen=16):
    codes, t0 = {}, time.time()
    frontier = ['0', '1']
    while frontier:
        q = frontier.pop(0)
        p = code_of(q, tab)
        if p is not None:
            codes[q] = p
            continue
        if len(q) < maxlen:
            frontier += [q + '0', q + '1']
        else:
            print('  table %d: %s no code' % (tab, q), flush=True)
    print('table %d: %d codes (%d patterns), kraft %.6f, longest %d, %.0f s' % (tab, len(codes), len(set(codes.values())),
          sum(2.0 ** -len(c) for c in codes), max(map(len, codes)), time.time() - t0), flush=True)
    return codes

if __name__ == '__main__':
    tabs = [int(a) for a in sys.argv[1:]] or list(range(8))
    data = json.load(open(OUT)) if os.path.exists(OUT) else {}
    for t in tabs:
        data[str(t)] = walk(t)
        json.dump(data, open(OUT, 'w'), indent=0)
