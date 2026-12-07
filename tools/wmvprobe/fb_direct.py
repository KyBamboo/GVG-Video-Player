# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Direct macroblocks in B fields: the later anchor a P/P pair whose every macroblock has the vector V from the earlier
anchor's field of the same parity (NUMREF 0, REFFIELD 1: the first macroblock's difference, the rest predicted, no
hybrid bits as all are alike), or of the other parity (REFFIELD 0); the B pair's first field all direct (none coded),
the second all intra. Every forward and backward vector pair (and reference fields) whose average is the macroblock
(2, 2) is searched for.

  python fb_direct.py
"""
import functools, itertools
import numpy as np
import fb as FB, fp as P, fp_pred as FP, flab as FL, ilab as I, ifp_mode as Mo, ifp as F

N = P.MBW * P.MBH
INTRA = FP.CODES['intra'] + '0' + FP.FM.I.ZL * 4 + FP.FM.I.ZC * 2
RAW = '00000'

def p_anchor(v, reffield, refdist=0):
    f = P.p_head(numref=0, reffield=reffield, mvmode='1mv', mbmodetab=0)
    f += FP.CODES['1mv'] + Mo.mv_bits(*v) + FP.CODES['1mv0'] * (N - 1)
    # (the second field reads its same parity too, so both fields move alike)
    g = P.p_head(numref=0, reffield=1, mvmode='1mv', mbmodetab=0) + FP.CODES['1mv'] + Mo.mv_bits(*v) + FP.CODES['1mv0'] * (N - 1)
    return FL.unit(FL.pair_head('P/P', refdist=refdist) + f + '0' * 16, g + '0' * 16)

def run(v, reffield, bfrac):
    first = FB.b_head(fwd='0' + '010' + '0' * P.MBH) + (FP.CODES['1mv0'] + '10') * N  # (none forward: BMVTYPE 10 direct)
    second = FB.b_head(fwd=RAW) + INTRA * N
    u = FL.unit(FL.pair_head('B/B', bfrac=FB.B.BFRAC[bfrac]) + first + '0' * 16, second + '0' * 16)
    a0 = FB.anchor(*FB.SEEDS[:2])
    fr, _ = I.decode(P.priv(), [a0, p_anchor(v, reffield), u], P.W_, P.H_)
    if len(fr) != 3:
        return None
    later = fr[2]
    refs = {'F0': P.field_of(fr[0], 0), 'F1': P.field_of(fr[0], 1), 'B0': P.field_of(later, 0), 'B1': P.field_of(later, 1)}
    pf = P.field_of(fr[1], 0)
    mb = pf[32:48, 32:48]
    preds = {}
    for name, ref in refs.items():
        ph = F._phases_of(ref, 0)
        off = 0 if name[1] == '0' else -2
        for vy in range(-12, 13):
            for vx in range(-24, 25):
                y = vy + off
                preds[(name, vx, vy)] = ph[(vx & 3, y & 3)][32 + (y >> 2) + 40:48 + (y >> 2) + 40, 32 + (vx >> 2) + 40:48 + (vx >> 2) + 40]
    fw = [k for k in preds if k[0][0] == 'F']
    bw = [k for k in preds if k[0][0] == 'B']
    hits = []
    # (match the average by halves: the forward prediction is close to 2 mb - backward)
    for kb in bw:
        need = 2 * mb - preds[kb]
        for kf in fw:
            if np.array_equal((preds[kf] + preds[kb] + 1) >> 1, mb):
                hits.append((kf, kb))
                if len(hits) > 6:
                    return hits
    return hits

if __name__ == '__main__':
    for v, reffield in (((8, 0), 1), ((12, -4), 1), ((8, 0), 0), ((-6, 8), 1)):
        for bfrac in ('1/2', '1/4', '3/4'):
            print('anchor vector', v, 'REFFIELD', reffield, 'BFRACTION', bfrac, '->', run(v, reffield, bfrac), flush=True)
