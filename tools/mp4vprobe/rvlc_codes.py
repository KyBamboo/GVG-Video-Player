# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The reversible coefficient codes (data partitioning with reversible_vlc), walked on Windows' decoder.

A data-partitioned frame of flat 8x8 tiles (feat_probe.py's layout: every macroblock's mcbpc and DC differences, the
DC marker, every ac_pred_flag and cbpy, then the blocks' AC) with block 0 of macroblock 0 coded: the bits under
test are its AC. For inter codes, a P frame over such an I frame: macroblock 0 inter with vector 0 and block 0
coded, the rest skipped (not_coded, mcbpc and vectors; the motion marker 1 1111 0000 0000 0001; cbpy; the blocks).

Blocks 0 and 1 are coded, block 1 with a known code after block 0's bits: a test passes only if block 0's codes took
exactly the bits they should (ending a block on the end of the data proved ambiguous: the stuffing after it was read
as a sign). A bit string s is
- a last code if s + sign + K decodes, block 0 one coefficient and block 1 K's;
- a not-last code if s + sign + K + K decodes likewise with K's coefficient after s's in block 0;
- else, up to 16 bits, a prefix of longer codes.
K: 1011 + sign (last, run 0, level 1) in both tables (checked first). The escape is tried in fixed-length forms.

rvlc_codes.py intra|inter     writes data/rvlc_intra.json or data/rvlc_inter.json"""
import json, os, sys
import numpy as np
import enc, ifr
import feat_probe as F
from mp4vlib import Vol, vos_vo_vol, vop_header, decode

QP = 8
W, H = F.W, F.H
HERE = os.path.dirname(os.path.abspath(__file__))
DC_MARKER = '1101011' + '000000000001'
MOTION_MARKER = '11111' + '000000000001'


def tiles():
    t = F.tiles(np.random.default_rng(5))
    return (np.full_like(t[0], 128), np.full_like(t[1], 128), np.full_like(t[2], 128))


T = tiles()
V = Vol(W, H, data_partitioned=True, reversible=True)


def iframe_bits(test=None, qp=QP):
    """The I frame: with test, macroblock 0's block 0 coded with those AC bits."""
    b = vos_vo_vol(V)
    vop_header(V, 'I', 0, qp, b=b)
    mbs = [(my, mx) for my in range(H // 16) for mx in range(W // 16)]
    for my, mx in mbs:
        b.code('1')
        for k in range(6):  # flat: every DC level what the prediction from 1024 gives, every difference 0
            enc.put_dc(b, 0, k >= 4)
    b.code(DC_MARKER)
    for my, mx in mbs:
        b.put(0, 1)
        b.code(enc.CBPY[12] if test is not None and (my, mx) == (0, 0) else '0011')  # blocks 0 and 1
    if test is not None:
        b.code(test)
    b.stuff()
    return b.bytes()


def pframe_bits(test):
    b = vop_header(V, 'P', 1, QP, fcode_f=1)
    mbs = [(my, mx) for my in range(H // 16) for mx in range(W // 16)]
    for i, (my, mx) in enumerate(mbs):
        if i == 0:
            b.put(0, 1)  # coded
            b.code('1')  # mcbpc: inter, cbpc 0
            b.code('1')  # mvd x 0
            b.code('1')  # mvd y 0
        else:
            b.put(1, 1)
    b.code(MOTION_MARKER)
    b.code(enc.CBPY[15 - 12])  # cbpy (inter: the intra code of the complement): blocks 0 and 1
    b.code(test)
    b.stuff()
    return b.bytes()


def build_i(test):
    return iframe_bits(test)


def decoded(test, inter):
    if not inter:
        f, *_ = decode([build_i(test)], W, H)
        if not f:
            return None
        g = f[0]
    else:
        f, *_ = decode([build_i(None), pframe_bits(test)], W, H)
        if len(f) < 2:
            return None
        g = f[1]
    y = g[0].astype(int)
    base = REF
    rest = y.copy()
    rest[:8, :16] = base[0][:8, :16]
    if not ((rest == base[0]).all() and (g[1].astype(int) == base[1]).all() and (g[2].astype(int) == base[2]).all()):
        return None
    return y[:8, :8] - base[0][:8, :8], y[:8, 8:16] - base[0][:8, 8:16]


BASIS = {}


def model(coefs, inter):
    key = (tuple(coefs), inter)
    if key not in BASIS:
        Fc = np.zeros(64)
        for pos, lev in coefs:
            Fc[ifr.ZIGZAG[pos]] = ifr.dequant(lev, QP)
        BASIS[key] = np.floor(ifr.idct_float(Fc.reshape(8, 8)) + 0.5)
    return BASIS[key]


def identify(blk, pair, inter):
    best = (1e9, None, None)
    for pos in range(0 if inter else 1, 64 - pair):
        for lev in list(range(1, 40)) + list(range(-1, -40, -1)):
            coefs = [(pos, lev)] + ([(pos + 1, 1)] if pair else [])
            e = np.abs(model(coefs, inter) - blk).max()
            if e < best[0]:
                best = (e, pos, lev)
            if e == 0:
                return best
    return best


K = '10110'


def test(s_, inter, pair):
    """(run, level) if s_ (+ sign 0) is a code of this kind, else None; 'broken' if nothing decodes."""
    start = 0 if inter else 1
    r = decoded(s_ + '0' + K + (K if pair else ''), inter)
    if r is None:
        return None
    b0, b1 = r
    if np.abs(b1 - model([(start, 1)], inter)).max() > 1:
        return None
    e, pos, lev = identify(b0, pair, inter)
    if e <= 1 and lev > 0:
        return pos - start, lev
    return None


def main():
    global REF
    inter = sys.argv[1] == 'inter'
    f, *_ = decode([build_i(None)], W, H)
    assert f, 'the plain frame doesn\'t decode'
    REF = [x.astype(int) for x in f[0]]
    start = 0 if inter else 1
    r = decoded(K + K, inter)
    assert r is not None and all(np.abs(x - model([(start, 1)], inter)).max() <= 1 for x in r), 'K is not (last, 0, 1)'
    codes, stack, probes = [], ['0', '1'], 0
    while stack:
        s_ = stack.pop(0)
        found = None
        for last in (1, 0):
            probes += 1
            t = test(s_, inter, not last)
            if t:
                found = [s_, last, t[0], t[1]]
                break
        if found:
            codes.append(found)
        elif len(s_) < 16:
            stack += [s_ + '0', s_ + '1']
    print('%d probes' % probes)
    kraft = sum(2.0 ** -(len(c[0]) + 1) for c in codes)
    print('%d codes in all, Kraft sum (with the sign) %.6f' % (len(codes), kraft))
    for last in (0, 1):
        for c in sorted((c for c in codes if c[1] == last), key=lambda c: (c[2], c[3])):
            print('  last %d run %2d level %2d  %s' % (c[1], c[2], c[3], c[0]))
    json.dump({'codes': codes}, open(os.path.join(HERE, 'data', 'rvlc_%s.json' % ('inter' if inter else 'intra')), 'w'), indent=0)


if __name__ == '__main__':
    main()
