# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""What a P field reads below a reference field of an odd height (frames of 64 x 66: fields of 33 lines, three
macroblock rows coded): an I/I pair of textured fields, then a P/P pair whose first field (one reference: REFFIELD 0 the
earlier frame's other parity, 1 its same parity) has one macroblock in the last row with a vector down whole lines, the
rest none coded and the second field the same with no vectors. The field's last visible line (32) of that macroblock
is compared with: the reference's line 32 repeated (by fields at the field's height), the coded lines beyond it (the
same I/I pair decoded at 64 x 96 shows them), the frame's last line repeated (by frame lines), an even height of 34.

  python fp_oddedge.py
"""
import numpy as np
import ilab as I, flab as FL, fp as P, fp_pred as FP, ffuzz as Z, ifp_mode as Mo

W, H, H2 = 64, 66, 96

def i_pair(seed, h):
    g = Z.FGen(W, h, seed)
    g.pq_fixed = 4
    a = g.i_field(0)
    b = g.i_field(1)
    return FL.unit(FL.pair_head('I/I') + a, b)

def run(reffield, vy, mx=1):
    g = Z.FGen(W, H, 1)
    n = (W // 16) * 3
    s = P.p_head(numref=0, reffield=reffield, mvmode='1mv', mbmodetab=0)
    for k in range(n):
        s += FP.CODES['1mv'] + Mo.mv_bits(0, vy) if k == 2 * (W // 16) + mx else FP.CODES['1mv0']
    second = P.p_head(numref=0, reffield=0, mvmode='1mv', mbmodetab=0) + FP.CODES['1mv0'] * n
    u1 = FL.unit(FL.pair_head('P/P') + s + '0' * 16, second + '0' * 16)
    fr, _ = I.decode(I.priv(W, H), [i_pair(101, H), u1], W, H)
    return fr

def extended(full, rpar, model, rows=140):
    """The reference field (33 lines shown) extended below as the model has it."""
    ref = full[rpar]
    out = np.zeros((rows, W), int)
    for y in range(rows):
        if model == 'by fields at 33':
            out[y] = ref[min(y, 32)]
        elif model == 'coded lines':
            out[y] = ref[min(y, 47)]
        elif model == 'by frame lines':
            out[y] = ref[y] if 2 * y + rpar <= 65 else full[1][32]
        else:
            out[y] = ref[min(y, 33)]
    return out

if __name__ == '__main__':
    tall, _ = I.decode(I.priv(W, H2), [i_pair(101, H2)], W, H2)
    full = {par: tall[0][0][par::2].astype(int) for par in (0, 1)}  # 48 coded lines a field
    for reffield in (0, 1):
        rpar = 1 if reffield == 0 else 0  # the top field reads the bottom one (0) or the top (1)
        off = -2 if reffield == 0 else 0
        for vy in (4, 8, 12, 28, 60):
            fr = run(reffield, vy)
            if len(fr) != 2:
                print('broken')
                continue
            line = fr[1][0][0::2][32, 16:32].astype(int)
            got = []
            for model in ('by fields at 33', 'coded lines', 'by frame lines', 'even height 34'):
                e = np.pad(extended(full, rpar, model), ((20, 0), (20, 20)), mode='edge')
                v = vy + off
                ph = P._phase_of(e, 0, v & 3, 0)
                pred = ph[20 + 32 + (v >> 2), 20 + 16:20 + 32]
                if np.array_equal(pred, line):
                    got.append(model)
            print('REFFIELD %d vy %d (%s field):' % (reffield, vy, 'bottom' if rpar else 'top'), got, flush=True)
