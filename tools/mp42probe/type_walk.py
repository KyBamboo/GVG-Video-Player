# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walks a version's macroblock type codes against Windows: every bit string up to 9 bits that isn't an extension of
one already found, put in a one-macroblock frame after a key frame of flat grey, with each meaning in turn (key frames:
an intra macroblock with this chroma pattern; P frames: an inter one, vector 0, or an intra one, with this pattern),
each with two different payloads; a code is taken when Windows' picture is the payload's exactly for both.

    py -3.11 type_walk.py VERSION [key|p]

What it found: v2 key frames 1, 01, 001, 000 (patterns 0, 3, 2, 1); v2 P frames inter 1, 00, 011, 01001 (patterns
0, 1, 2, 3; 01001 with cbpy uninverted: m2p.py), intra 0101, 0100001, 0100000, 010001 (0, 1, 2, 3); v1 H.263's mcbpc
(its P frames' intra codes found with cbpy inverted)."""
import itertools, random, sys
import numpy as np
import m2lib as M2, m2key as K, m2p as P

Q = 4
TI, TC = K.TABLES['intra'], K.TABLES['inter']


def blocks(f):
    return [f[0][:8, :8], f[0][:8, 8:], f[0][8:, :8], f[0][8:, 8:], f[1], f[2]]


def residual(pos, lev, dc=0):
    F = np.zeros(64, np.int64)
    F[K.ZIGZAG[pos]] = K.E.dequant_h263(lev, Q)
    F[0] += dc
    return K.IF.mpeg2_ref(F.reshape(8, 8))


def inter_payload(version, cbpc, variant):
    """cbpy, a zero vector, a coefficient in block 0 and the coded chroma blocks; the picture it should give."""
    (last, run, lev), sign = [((1, 1, 1), '0'), ((1, 0, 3), '1')][variant]
    blks = [0] + ([4] if cbpc & 2 else []) + ([5] if cbpc & 1 else [])
    code = TC.code[last, run, lev] + sign
    inv = version == 1 or cbpc != 3
    bits = K.E.CBPY[15 - 8 if inv else 8] + P.MVD[0] + P.MVD[0] + ''.join(code if k in blks else '' for k in range(6))
    lev = -lev if sign == '1' else lev
    return bits, [np.clip(128 + residual(run, lev), 0, 255) if k in blks else np.full((8, 8), 128) for k in range(6)]


def intra_payload(version, cbpc, variant, key):
    """[ac_pred_flag], cbpy, DC differences, a coefficient in block 0 and the coded chroma blocks."""
    diffs = [[5, -3, 2, 7, -4, 6], [-4, 2, 0, 1, -3, 5]][variant]
    blks = [0] + ([4] if cbpc & 2 else []) + ([5] if cbpc & 1 else [])
    if version == 1:  # each plane's previous block
        vals, p = [], [128, 128, 128]
        for k, d in enumerate(diffs):
            pl = 0 if k < 4 else k - 3
            p[pl] += d
            vals.append(p[pl])
    else:  # gradients, ties from the top; a lone macroblock: block 1 from 0, 2 from 0, 3 from 1 (tie) or 2
        m = K.Key2(1, 1, Q, random.Random(0))
        m.acpreds = {(0, 0): 0}
        m.spec = {(0, k % 2, k // 2) if k < 4 else (k - 3, 0, 0): (diffs[k], []) for k in range(6)}
        m.frame_bits()
        vals = [int(m.dc[0][(k % 2, k // 2)]) for k in range(4)] + [int(m.dc[1][(0, 0)]), int(m.dc[2][(0, 0)])]
    cbpy = 15 - 8 if version == 1 and not key else 8
    bits = ('0' if version == 2 else '') + K.E.CBPY[cbpy]
    want = []
    for k in range(6):
        t = TI if k < 4 else TC
        bits += K.dc_bits(diffs[k], k >= 4) + (t.code[(1, 1 + variant, 1)] + '0' if k in blks else '')
        want.append(np.clip(residual(2 + variant, 1, 8 * vals[k]), 0, 255) if k in blks else np.full((8, 8), vals[k]))
    return bits, want


def main():
    version = int(sys.argv[1]) if len(sys.argv) > 1 else 2
    key = len(sys.argv) > 2 and sys.argv[2] == 'key'
    tag = 'MPG4' if version == 1 else 'MP42'
    grey = K.Key2(1, 1, Q, random.Random(1), coded_odds=0, dc_range=0, version=version)
    ib = K.i_header(Q, 23, version) + grey.frame_bits()
    found = {}
    for code in (''.join(c) for n in range(1, 10) for c in itertools.product('01', repeat=n)):
        if any(code.startswith(f) for f in found):
            continue
        for kind in (('intra',) if key else ('inter', 'intra')):
            for cbpc in range(4):
                ok = True
                for variant in (0, 1):
                    pay, want = (inter_payload(version, cbpc, variant) if kind == 'inter' else
                                 intra_payload(version, cbpc, variant, key))
                    if key:
                        units = [K.i_header(Q, 23, version) + code + pay]
                    else:
                        units = [ib, P.p_header(Q, 1, version, False) + ('0' if version == 1 else '') + code + pay] \
                            if version == 1 else [ib, P.p_header(Q, 0) + code + pay]
                    fr, _, _ = M2.decode(units, 16, 16, tag)
                    if len(fr) < len(units) or not all(np.array_equal(x.astype(int), np.asarray(y, int))
                                                       for x, y in zip(blocks(fr[-1]), want)):
                        ok = False
                        break
                if ok and code not in found:
                    found[code] = (kind, cbpc)
                    print('%-10s %s, chroma pattern %d' % (code, kind, cbpc), flush=True)
    print(found)


if __name__ == '__main__':
    main()
