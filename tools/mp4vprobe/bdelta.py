# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The direct mode delta vector: one co-located 1-vector macroblock, one direct B macroblock with a chosen delta;
which variant of the rule gives Windows' picture.

Variants of (forward, backward) per component from V (co-located), d (delta):
  A: f = TRB V / TRD + d, b = d ? f - V : (TRB - TRD) V / TRD   (per component)
  B: as A but the backward rule chosen by the whole delta vector being zero
  C: delta in quarter... (f = TRB V / TRD + d / 2)"""
import sys
import numpy as np
import benc, penc, pfr, mc
from mp4vlib import Vol, vos_vo_vol, decode, Bits, vop_header


def frame(v, rng, V, d, trb, trd, delta_fcode_writer):
    tl = pfr.tiles(rng, v.w, v.h)
    bi = vos_vo_vol(v)
    past = pfr.iframe(v, tl, bi)
    pm = [[dict(kind='inter', dq=0, mvs=[V] * 4, coefs=[[]] * 6) for _ in range(v.w // 16)] for _ in range(v.h // 16)]
    pf = penc.PFrame(v, pm, 2, fcode=2, time=trd)
    unit_p = pf.encode(past)
    b = Bits()
    vop_header(v, 'B', trb, 4, fcode_f=2, fcode_b=2, b=b)
    for _ in range((v.w // 16) * (v.h // 16)):
        b.code('01')  # modb: mb_type, no cbpb
        b.code('1')   # direct
        delta_fcode_writer(b, d)
    b.stuff()
    f, *_ = decode([bi.bytes(), unit_p, b.bytes()], v.w, v.h)
    return (past, pf.picture, [x.astype(int) for x in f[1]]) if len(f) == 3 else None


def predict(past, future, V, f, bk, x0, y0):
    bf = benc.BFrame.__new__(benc.BFrame)
    pf_ = bf.predict4(past, x0, y0, [f] * 4)
    pb_ = bf.predict4(future, x0, y0, [bk] * 4)
    return [(a + c + 1) >> 1 for a, c in zip(pf_, pb_)]


def variants(V, d, trb, trd):
    t = benc.tdiv
    out = {}
    f = tuple(t(trb * V[i], trd) + d[i] for i in range(2))
    out['A'] = (f, tuple(f[i] - V[i] if d[i] else t((trb - trd) * V[i], trd) for i in range(2)))
    out['B'] = (f, tuple(f[i] - V[i] for i in range(2)) if any(d) else tuple(t((trb - trd) * V[i], trd) for i in range(2)))
    return out


def main():
    rng = np.random.default_rng(int(sys.argv[1]) if len(sys.argv) > 1 else 1)
    v = Vol(32, 16)
    for V, d, trb, trd in (((4, 2), (1, 0), 1, 2), ((6, -4), (0, 1), 1, 3), ((-6, 3), (2, -1), 2, 3), ((5, 5), (-1, -1), 1, 2)):
        for name, writer in (('f_code 1', lambda b, d: [penc.put_mvd(b, c, 1) for c in d]),
                             ('f_code fwd (2)', lambda b, d: [penc.put_mvd(b, c, 2) for c in d])):
            r = frame(v, rng, V, d, trb, trd, writer)
            if r is None:
                print('V %s d %s, delta written at %s: no frame' % (V, d, name))
                continue
            past, future, got = r
            fits = [k for k, (f, bk) in variants(V, d, trb, trd).items()
                    if all((predict(past, future, V, f, bk, 16 * mx, 0)[i] == got[i][:, 16 * mx // (1 if i == 0 else 2):][:16 if i == 0 else 8, :16 if i == 0 else 8]).all()
                           for mx in range(2) for i in range(3))]
            print('V %s d %s trb %d trd %d, delta written at %s: fits %s' % (V, d, trb, trd, name, fits))


if __name__ == '__main__':
    main()
