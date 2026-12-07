# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""What a field vector's vertical part means in interlaced frame P pictures: a two-field-vector macroblock (mode 11,
2MVBP 11 both: data/ibp_codes.json) over a textured reference, each vertical value tried against hypotheses.

  H frame: the vector in frame quarter pels on the whole reference, the field's lines of that prediction taken
  H same:  the vector in field quarter pels within the reference's field of the same parity
  H split: whole frame lines (v >> 2) choose the reference field (odd: the other parity) and the line offset in it,
           the fraction (v & 3) a quarter of a field line within it
  H fq:    v in field quarter pels, bit 2 choosing the other parity

  python ifp_fieldmv.py
"""
import numpy as np
import ifp as F, ifp_mode as Mo, ifp_mode2 as M

SEED = 101

def ref_field(parity):
    r = F.setup(SEED)[2][0]
    return r[parity::2]

def field_pred_from(plane_parity, mv, x0, fy0, rnd=0):
    """8 field lines x 16 of the reference field plane_parity at field line fy0 + vector mv in field quarter pels."""
    ph = F._phases_of(ref_field(plane_parity), rnd)[(mv[0] & 3, mv[1] & 3)]
    x, y = x0 + (mv[0] >> 2) + 40, fy0 + (mv[1] >> 2) + 40
    return ph[y:y + 8, x:x + 16]

def hyps(b, v, x0, y0):
    out = {}
    fr = F.predict((0, v), x0, y0, 16, 16, seed=SEED)
    out['frame'] = fr[b::2]
    out['same'] = field_pred_from(b, (0, v), x0, y0 // 2)
    whole, frac = v >> 2, v & 3
    par = (b + whole) & 1
    # frame line y0 + b + whole of the reference: in its field, line (y0 + b + whole) >> 1
    out['split'] = field_pred_from(par, (0, frac), x0, (y0 + b + whole) >> 1)
    par2 = b ^ ((v >> 2) & 1)
    out['fq'] = field_pred_from(par2, (0, v & ~4 if v >= 0 else -((-v) & ~4)), x0, y0 // 2)
    return out

if __name__ == '__main__':
    M.HDR = dict(four=0, mbmodetab=0)
    x0, y0 = Mo.LX * 16, Mo.LY * 16
    tally = {}
    for v in range(-12, 13):
        bits = '11' + '11' + M.mvb((-4, v) if v == 0 else (0, v)) + M.mvb((4, 0) if v == 0 else (0, v))
        f = F.p_frame(bits, seed=SEED, mx=Mo.LX, my=Mo.LY, four=0, mbmodetab=0)
        if F.broken(f):
            print(v, 'broken')
            continue
        out = F.mb_of(f, Mo.LX, Mo.LY)
        row = []
        for b in (0, 1):
            h = hyps(b, v, x0, y0) if v else {}
            ok = [k for k, p in h.items() if np.array_equal(out[b::2], p)]
            row.append('%s: %s' % ('top' if b == 0 else 'bottom', ','.join(ok) or '-'))
            for k in ok:
                tally[k] = tally.get(k, 0) + 1
        print('v %3d  %s' % (v, '   '.join(row)), flush=True)
    print(tally)
