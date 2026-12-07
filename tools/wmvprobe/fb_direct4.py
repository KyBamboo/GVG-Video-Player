# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Direct macroblocks in B fields over an anchor macroblock of four vectors: the later anchor a P/I pair whose P field
(the first, top) is intra but for macroblock (2, 2), of four vectors with two references (NUMREF 1, mixed), each block
naming either; the B pair's first field (top) intra but for (2, 2), direct. Each anchor block's reference and vector
are read from its luma; then every forward and backward (reference field, vector) whose average is the B macroblock.

  python fb_direct4.py [N] [mode]      saves data/fb_direct4.json
"""
import json, os, sys
import numpy as np
from numpy.lib.stride_tricks import sliding_window_view as win
import fb as FB, fp as P, fp_pred as FP, fp_pred2 as F2, flab as FL, ilab as I, ifp as F, ifb as B, ifp_mode2 as M2

HERE = os.path.dirname(os.path.abspath(__file__))
N = P.MBW * P.MBH
SEEDS = (100, 101, 102)  # the earlier anchor's top and bottom fields, the later anchor's I field (bottom)
MODES = {v.split(' (')[0]: k for k, v in json.load(open(os.path.join(HERE, 'data', 'fmbmode_codes.json')))['mixed0'].items()}
BP4 = {v: k for k, v in M2.BPT['4mv0'].items()}
P_INTRA = MODES['intra'] + '0' + FP.FM.I.ZL * 4 + FP.FM.I.ZC * 2
B_INTRA = FP.CODES['intra'] + '0' + FP.FM.I.ZL * 4 + FP.FM.I.ZC * 2
TX, TY = 2, 2

def run(flags, diffs, mode='1mv', bfrac='1/2'):
    s = P.p_head(numref=1, mvmode='mixed', mbmodetab=0, imvtab=0, bp4tab=0)
    for k in range(N):
        if (k % P.MBW, k // P.MBW) == (TX, TY):
            s += MODES['4mv'] + BP4[15] + ''.join(F2.mv2_bits(v, fl) for v, fl in zip(diffs, flags))
        else:
            s += P_INTRA
    u0 = FL.unit(FL.pair_head('I/I') + P.ref_bits(SEEDS[0]), P.ref_bits(SEEDS[1]))
    u1 = FL.unit(FL.pair_head('P/I') + s + '0' * 16, P.ref_bits(SEEDS[2]))
    first = FB.b_head(mvmode=mode, fwd='0' + '010' + '0' * P.MBH)
    for k in range(N):
        first += FP.CODES['1mv0'] + '10' if (k % P.MBW, k // P.MBW) == (TX, TY) else B_INTRA
    second = FB.b_head(fwd='00000') + B_INTRA * N
    u2 = FL.unit(FL.pair_head('B/B', bfrac=B.BFRAC[bfrac]) + first + '0' * 16, second + '0' * 16)
    fr, _ = I.decode(P.priv(), [u0, u1, u2], P.W_, P.H_)
    if len(fr) != 3 or P.broken(fr[2]):
        return None
    refs = {'F0': P.field_of(fr[0], 0), 'F1': P.field_of(fr[0], 1), 'B0': P.field_of(fr[2], 0), 'B1': P.field_of(fr[2], 1)}
    # the anchor's blocks: from the earlier anchor's top ('same') or bottom ('opp', half a line up)
    pf = refs['B0']
    blocks = []
    for n in range(4):
        x0, y0 = TX * 16 + (n & 1) * 8, TY * 16 + (n >> 1) * 8
        blk = pf[y0:y0 + 8, x0:x0 + 8]
        hits = []
        for name, which, off in (('F0', 'same', 0), ('F1', 'opp', -2)):
            for (fx, fy), ph in F._phases_of(refs[name], 0).items():
                a = ph[y0 + 40 - 12:y0 + 40 + 12 + 8, x0 + 40 - 12:x0 + 40 + 12 + 8]
                hit = (win(a, (8, 8)) == blk).all(axis=(2, 3))
                for j, i in zip(*np.nonzero(hit)):
                    hits.append((which, ((int(i) - 12) * 4 + fx, (int(j) - 12) * 4 + fy - off)))
        blocks.append(hits)
    # the B macroblock: pairs of predictions
    bf = P.field_of(fr[1], 0)
    mb = bf[TY * 16:TY * 16 + 16, TX * 16:TX * 16 + 16]
    preds = {}
    for name, ref in refs.items():
        ph = F._phases_of(ref, 0)
        off = 0 if name[1] == '0' else -2
        for vy in range(-8, 9):
            for vx in range(-12, 13):
                y = vy + off
                if mode in ('hpel-bilin',):
                    preds[(name, vx, vy)] = P.bilinear(ref, TX * 16, TY * 16, vx, y, 16, 16)
                else:
                    preds[(name, vx, vy)] = ph[(vx & 3, y & 3)][TY * 16 + (y >> 2) + 40:TY * 16 + 16 + (y >> 2) + 40, TX * 16 + (vx >> 2) + 40:TX * 16 + 16 + (vx >> 2) + 40]
    fk = [k for k in preds if k[0][0] == 'F']
    FA = np.stack([preds[k] for k in fk])
    pairs = []
    for kb in (k for k in preds if k[0][0] == 'B'):
        ok = (((FA + preds[kb] + 1) >> 1) == mb).all(axis=(1, 2))
        pairs += [(fk[i], kb) for i in np.nonzero(ok)[0]]
    return {'blocks': blocks, 'pairs': pairs[:8]}

if __name__ == '__main__':
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 20
    mode = sys.argv[2] if len(sys.argv) > 2 else '1mv'
    rng = np.random.default_rng(81)
    out = []
    for k in range(n):
        flags = [int(rng.integers(2)) for _ in range(4)]
        diffs = [FP.mv(rng, 8) for _ in range(4)]
        r = run(flags, diffs, mode)
        if r is None:
            print('broken', flags, diffs)
            continue
        print([b[:2] for b in r['blocks']], '->', r['pairs'][:4], flush=True)
        out.append(r)
    json.dump(out, open(os.path.join(HERE, 'data', 'fb_direct4.json'), 'w'), indent=0)
