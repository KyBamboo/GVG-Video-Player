# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The P-VOP mcbpc table, walked: macroblock type (0 inter, 1 inter + dquant, 2 four vectors, 3 intra, 4 intra +
dquant) and cbpc.

Reference flat 128, quant 3. Macroblock 0 is written for a meaning: inter types with cbpy 'none' ('11'), zero
vectors ('1' '1', four pairs for type 2), dquant '10' (+1) for types 1 and 4; intra types with ac_pred 0, cbpy
'none' ('0011'), every DC at 128 (difference 0: the neighbours are inter, so nothing to predict from); chroma
blocks per cbpc with one coefficient: inter (last, run 1, level 2), intra (last, position 1, level 1).
Macroblock 1 follows in one of two ways (other bits after the candidate). Fits if both decode exact."""
import itertools, json, os
import numpy as np
from mp4vlib import Vol
import pfr, ifr, vlc

W, H = 64, 32
QP = 3
v = Vol(W, H)
_rng = np.random.default_rng(11)
FLAT = (_rng.integers(50, 206, (H // 8, W // 8)), _rng.integers(50, 206, (H // 16, W // 16)),
        _rng.integers(50, 206, (H // 16, W // 16)))  # textured: a misread vector shows
REF = pfr.reference_picture(FLAT)
INTER = vlc.Table('tcoef_inter.json')
INTRA = vlc.intra()
here = os.path.dirname(os.path.abspath(__file__))


def chroma_model(intra, qp):
    if intra:
        return ifr.block_of([(1, 6)], qp)
    F = np.zeros(64)
    F[ifr.ZIGZAG[1]] = ifr.dequant(6, qp)
    return np.clip(128 + np.floor(ifr.idct_float(F.reshape(8, 8)) + 0.5), 0, 255)


def write_mb(p, code, mtype, cbpc):
    p.put(0, 1)
    p.code(code)
    intra = mtype >= 3
    if intra:
        p.put(0, 1)
        p.code('0011')
    else:
        p.code('11')
    if mtype in (1, 4):
        p.code('10')
    if not intra:
        p.code('11' * (4 if mtype == 2 else 1))
    for k in range(6):
        if intra:
            p.code('11' if k >= 4 else '011')
        if k >= 4 and cbpc >> (5 - k) & 1:
            p.code(INTRA.event(1, 0, 6) if intra else INTER.event(1, 1, 6))


def fits(code, mtype, cbpc, stuffing=''):
    for ctx in (0, 1):
        def write(p):
            if stuffing:
                p.code('0')  # not_coded, then the stuffing and the code
                p.code(stuffing)
                pp = []
            write_mb(p, code, mtype, cbpc) if not stuffing else write_mb_after_stuffing(p, code, mtype, cbpc)
            if ctx:  # inter, cbpc 00, block 0 only (cbpy '1011'), one coefficient
                p.put(0, 1); p.code('1'); p.code('1011'); p.code('1'); p.code('1'); p.code(INTER.event(1, 1, 6))
            for _ in range((W // 16) * (H // 16) - 1 - ctx):
                p.put(1, 1)
        out = pfr.run(v, FLAT, write, qp=QP)
        if out is None:
            return False
        q = QP + (1 if mtype in (1, 4) else 0)
        want = [x.astype(float).copy() for x in REF]
        if mtype >= 3:  # intra: its own picture
            want[0][:16, :16] = 128
            want[1][:8, :8] = 128
            want[2][:8, :8] = 128
        for k in (4, 5):
            if cbpc >> (5 - k) & 1:
                base = 128 if mtype >= 3 else REF[k - 3][0, 0]
                want[k - 3][:8, :8] = chroma_model(mtype >= 3, q) - 128 + base
        if ctx:
            want[0][:8, 16:24] = chroma_model(False, q) - 128 + REF[0][0, 16]  # the new quant carries on
        for i in range(3):
            if not (np.abs(out[i] - want[i]) <= 1).all():
                return False
            exact = np.ones(out[i].shape, bool)  # pixels with nothing coded must be exact
            if i == 0 and ctx:
                exact[:8, 16:24] = False
            if i and cbpc >> (5 - (i + 3)) & 1:
                exact[:8, :8] = False
            if not (out[i][exact] == want[i][exact]).all():
                return False
    return True


def write_mb_after_stuffing(p, code, mtype, cbpc):
    # write_mb without its not_coded bit (already written before the stuffing)
    sub = []
    class P:
        def put(self, value, n):
            sub.append(('put', value, n))
        def code(self, s):
            sub.append(('code', s))
    write_mb(P(), code, mtype, cbpc)
    for op in sub[1:]:
        p.put(op[1], op[2]) if op[0] == 'put' else p.code(op[1])


def main():
    meanings = [(t, c) for t in range(5) for c in range(4)]
    found = {}
    for n in range(1, 10):
        for bits in itertools.product('01', repeat=n):
            s = ''.join(bits)
            if any(s.startswith(k) for k in found):
                continue
            hits = [m for m in meanings if fits(s, *m)]
            if len(hits) == 1:
                found[s] = hits[0]
            elif len(hits) > 1:
                print('%s fits %s' % (s, hits))
    stuffing = [s for s in ('000000001', '00000001', '0000000001') if fits('1', 0, 0, stuffing=s)]
    kraft = sum(2.0 ** -len(c) for c in found)
    print('%d codes, Kraft %.6f; stuffing: %s' % (len(found), kraft, stuffing))
    for s, (t, c) in sorted(found.items(), key=lambda x: x[1]):
        print('  type %d cbpc %d%d  %s' % (t, c >> 1, c & 1, s))
    json.dump({'codes': {s: list(m) for s, m in found.items()}, 'stuffing': stuffing},
              open(os.path.join(here, 'data', 'mcbpc_p.json'), 'w'), indent=1)


if __name__ == '__main__':
    main()
