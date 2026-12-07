# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The I-VOP mcbpc table, walked: macroblock type (3 intra, 4 intra + dquant) and cbpc (chroma blocks coded).

For each bit string and each meaning, macroblock 0 is written that way: cbpy 'none', its chroma blocks with a
last coefficient per cbpc ('0111' + sign), type 4 with dquant '10' after cbpy. The meaning fits if the frame
decodes, the chroma blocks meant to have a coefficient aren't flat and all other blocks are."""
import itertools, json, os
import numpy as np
from mp4vlib import Bits, Vol, vos_vo_vol, vop_header, decode
import ifr

L1 = '01110'
W, H = 64, 32


def build(code, mtype, cbpc, stuffing='', dquant='10'):
    v = Vol(W, H)
    b = vos_vo_vol(v)
    vop_header(v, 'I', 0, 3, b=b)
    for mb in range((W // 16) * (H // 16)):
        if mb == 0:
            b.code(stuffing + code)
        else:
            b.code('1')
        b.put(0, 1)
        b.code('0011')
        if mb == 0 and mtype == 4:
            b.code(dquant)
        for k in range(6):
            b.code('11' if k >= 4 else '011')
            if mb == 0 and k >= 4 and cbpc >> (5 - k) & 1:
                b.code(L1)
    b.stuff()
    return b.bytes()


def fits(code, mtype, cbpc, stuffing='', dquant='10'):
    """The new quant macroblock 0 decodes with (3 for type 3), or None."""
    f, *_ = decode([build(code, mtype, cbpc, stuffing, dquant)], W, H)
    if not f:
        return None
    y, u, v = (x.astype(int) for x in f[0])
    if not (y == 128).all():
        return None
    for q in ([3] if mtype == 3 else [1, 2, 4, 5]):
        one = ifr.block_of([(1, 1)], q)
        ok = True
        for k, plane in ((4, u), (5, v)):
            want = np.full(plane.shape, 128.0)
            if cbpc >> (5 - k) & 1:
                want[:8, :8] = one
            ok = ok and (plane == want).all()
        if ok:
            return q
    return None


meanings = [(t, c) for t in (3, 4) for c in range(4)]
found = {}
for n in range(1, 10):
    for bits in itertools.product('01', repeat=n):
        s = ''.join(bits)
        if any(s.startswith(k) for k in found):
            continue
        hits = [m for m in meanings if fits(s, *m) is not None]
        if len(hits) == 1:
            found[s] = hits[0]
        elif len(hits) > 1:
            print('%s fits %s' % (s, hits))
stuffing = [s for s in ('000000001', '00000001', '0000000001') if fits('1', 3, 0, stuffing=s) is not None]
type4 = [c for c, m in found.items() if m[0] == 4 and m[1] == 3][:1]
if type4:
    print('dquant meanings:', {dq: fits(type4[0], 4, 3, dquant=dq) for dq in ('00', '01', '10', '11')})
kraft = sum(2.0 ** -len(c) for c in found)
print('%d codes, Kraft %.6f; stuffing that a macroblock may start with: %s' % (len(found), kraft, stuffing))
for s, (t, c) in sorted(found.items(), key=lambda x: x[1]):
    print('  type %d cbpc %d%d  %s' % (t, c >> 1, c & 1, s))
json.dump({'codes': {s: list(m) for s, m in found.items()}, 'stuffing': stuffing},
          open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'data', 'mcbpc_i.json'), 'w'), indent=1)
