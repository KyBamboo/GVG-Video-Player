# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Direct macroblocks in B fields, by field order (TFF) and the B field's mode: fb_direct.py's set-up with textured
fields (ref_bits seeds of 100 and up), every pair in the order TFF says. The later anchor a P/P pair whose every
macroblock has the vector V (NUMREF 0, REFFIELD as given; its second field REFFIELD 1); the B pair's first field all
direct (none coded), its second all intra. For macroblock (2, 2) every forward and backward (reference field, vector)
near the expected is tried; the hits printed with what vc1.c's rule gives.

  python fb_direct2.py
"""
import numpy as np
import fb as FB, fp as P, fp_pred as FP, flab as FL, ilab as I, ifp_mode as Mo, ifp as F, ifb as B

N = P.MBW * P.MBH
INTRA = FP.CODES['intra'] + '0' + FP.FM.I.ZL * 4 + FP.FM.I.ZC * 2
SEEDS = (100, 101, 102)

def p_anchor(v, reffield, tff):
    f = P.p_head(numref=0, reffield=reffield, mvmode='1mv', mbmodetab=0)
    f += FP.CODES['1mv'] + Mo.mv_bits(*v) + FP.CODES['1mv0'] * (N - 1)
    g = P.p_head(numref=0, reffield=1, mvmode='1mv', mbmodetab=0) + FP.CODES['1mv'] + Mo.mv_bits(*v) + FP.CODES['1mv0'] * (N - 1)
    return FL.unit(FL.pair_head('P/P', tff=tff) + f + '0' * 16, g + '0' * 16)

def run(v, reffield, tff, mode='1mv', bfrac='1/2', mx=2, my=2):
    first = FB.b_head(mvmode=mode, fwd='0' + '010' + '0' * P.MBH) + (FP.CODES['1mv0'] + '10') * N
    second = FB.b_head(fwd='00000') + INTRA * N
    u = FL.unit(FL.pair_head('B/B', tff=tff, bfrac=B.BFRAC[bfrac]) + first + '0' * 16, second + '0' * 16)
    a0 = FL.unit(FL.pair_head('I/I', tff=tff) + P.ref_bits(SEEDS[0]), P.ref_bits(SEEDS[1]))
    fr, _ = I.decode(P.priv(), [a0, p_anchor(v, reffield, tff), u], P.W_, P.H_)
    if len(fr) != 3:
        return 'broken (%d frames)' % len(fr)
    par = 0 if tff else 1  # the B pair's first field
    refs = {'F0': P.field_of(fr[0], 0), 'F1': P.field_of(fr[0], 1), 'B0': P.field_of(fr[2], 0), 'B1': P.field_of(fr[2], 1)}
    pf = P.field_of(fr[1], par)
    mb = pf[my * 16:my * 16 + 16, mx * 16:mx * 16 + 16].astype(int)
    preds = {}
    for name, ref in refs.items():
        ph = F._phases_of(ref, 0)
        off = 0 if int(name[1]) == par else (2 if par else -2)
        for vy in range(-10, 11):
            for vx in range(-20, 21):
                y = vy + off
                if mode == 'hpel-bilin':  # (bilinear luma)
                    preds[(name, vx, vy)] = P.bilinear(ref, mx * 16, my * 16, vx, y, 16, 16).astype(int)
                    continue
                preds[(name, vx, vy)] = ph[(vx & 3, y & 3)][my * 16 + (y >> 2) + 40:my * 16 + 16 + (y >> 2) + 40,
                                                         mx * 16 + (vx >> 2) + 40:mx * 16 + 16 + (vx >> 2) + 40].astype(int)
    fk = [k for k in preds if k[0][0] == 'F']
    bk = [k for k in preds if k[0][0] == 'B']
    FA = np.stack([preds[k] for k in fk])
    hits = []
    for kb in bk:
        ok = (((FA + preds[kb] + 1) >> 1) == mb).all(axis=(1, 2))
        for i in np.nonzero(ok)[0]:
            hits.append((fk[i], kb))
    return hits

def ours(v, rf, mode, bfrac=128):
    half = mode in ('1mv-hpel', 'hpel-bilin')
    out = []
    for n in (bfrac, bfrac - 256):
        out.append(tuple(2 * ((c * n + 255) >> 9) if half else (c * n + 128) >> 8 for c in v))
    return out

if __name__ == '__main__':
    import sys
    vs = [(10, 3), (8, 0), (9, 5), (-6, 7)]
    for tff in (1, 0):
        for reffield in (1, 0):
            for mode in ('1mv', 'hpel-bilin'):
                for v in vs:
                    h = run(v, reffield, tff, mode)
                    print('TFF', tff, 'anchor REFFIELD', reffield, 'B', mode, 'V', v, 'ours', ours(v, reffield, mode),
                          '->', h[:6] if isinstance(h, list) else h, flush=True)
