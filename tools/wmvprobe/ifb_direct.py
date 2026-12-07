# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Direct macroblocks of interlaced frame B pictures over an anchor macroblock of two field vectors: the P anchor's last
macroblock has field vectors (top T, bottom U), the rest skipped; the B picture is all direct and skipped. For each
field of the B macroblock, the vectors v (quarter pels) whose halves (forward (v * 128 + 128) >> 8, backward
(v * -128 + 128) >> 8: BFRACTION 1/2) predict its lines, by field vectors or by a frame vector.

  python ifb_direct.py
"""
import numpy as np
import ifp as F, ifb as B, ifp_mode2 as M, ilab as I
import json, os

HERE = os.path.dirname(os.path.abspath(__file__))
BP2 = {v: k for k, v in json.load(open(os.path.join(HERE, 'data', 'ibp_codes.json')))['2mv0'].items()}
SEED = 101
N = F.MBW * F.MBH
LX, LY = F.MBW - 1, F.MBH - 1

def scale(v, back):
    n = 128 - (256 if back else 0)
    return (v * n + 128) >> 8

def run(T, U):
    p, ref_u, ref = F.setup(SEED)
    pbits = F.p_header() + '1' * (N - 1) + '0' + '11' + BP2[3] + M.mvb(T) + M.mvb(U)
    bbits = B.b_header(direct=B.all_set(), skip=B.all_set(), intcomp='0', bp4tab=0)
    fr, _ = I.decode(p, [ref_u, I.unit(pbits), I.unit(bbits)], F.W_, F.H_)
    return ref[0].astype(np.int64), fr[2][0].astype(np.int64), fr[1][0].astype(np.int64)

def field_pred(pic, mv, b):
    x0, y0 = LX * 16, LY * 16
    line = y0 + b + (mv[1] >> 2)
    ph = F._phases_of(pic[line & 1::2], 0)[(mv[0] & 3, mv[1] & 3)]
    x, y = x0 + (mv[0] >> 2) + 40, (line >> 1) + 40
    return ph[y:y + 8, x:x + 16]

def frame_pred(pic, mv):
    ph = F._phases_of(pic, 0)[(mv[0] & 3, mv[1] & 3)]
    x, y = LX * 16 + (mv[0] >> 2) + 40, LY * 16 + (mv[1] >> 2) + 40
    return ph[y:y + 16, x:x + 16]

if __name__ == '__main__':
    for T, U in (((8, 4), (-4, 8)), ((6, -2), (2, 10)), ((-5, 3), (7, -7)), ((12, 0), (0, 0))):
        Iref, Pref, Bpic = run(T, U)
        mb = Bpic[LY * 16:LY * 16 + 16, LX * 16:LX * 16 + 16]
        out = []
        for b in (0, 1):
            hits_f, hits_fr = [], []
            for vy in range(-16, 17):
                for vx in range(-16, 17):
                    v = (vx, vy)
                    fw = (scale(vx, False), scale(vy, False)); bw = (scale(vx, True), scale(vy, True))
                    if np.array_equal(mb[b::2], (field_pred(Iref, fw, b) + field_pred(Pref, bw, b) + 1) >> 1):
                        hits_f.append(v)
                    if np.array_equal(mb[b::2], ((frame_pred(Iref, fw) + frame_pred(Pref, bw) + 1) >> 1)[b::2]):
                        hits_fr.append(v)
            out.append('field %d: by fields %s, by frame %s' % (b, hits_f[:4], hits_fr[:4]))
        print('anchor T %s U %s -> %s' % (T, U, ' | '.join(out)), flush=True)
