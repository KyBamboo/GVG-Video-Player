# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8's loop filter, first look: DC-only key frames with chosen block levels (flat background, one block
different), decoded with the loop switch on; the rows and columns across the odd block's edges.

  python lf_probe.py
"""
import numpy as np
import w8lab as E, w7lab as K, w7frame as WF, w7model as M


def dc_frame(levels, q):
    """Key-frame macroblock bits for DC-only blocks with these levels: levels = (Y (2 mbh x 2 mbw), U, V) arrays."""
    Y, U, V = levels
    mbh, mbw = U.shape
    p0 = M.dc_pred0(q)
    got = [{}, {}, {}]

    def pred(pl, bx, by):
        d = got[pl]
        a, b, c = d.get((bx - 1, by), p0), d.get((bx - 1, by - 1), p0), d.get((bx, by - 1), p0)
        return c if abs(a - b) < abs(b - c) else a

    out = ''
    for mby in range(mbh):
        for mbx in range(mbw):
            out += '1' + '0'
            for i in range(6):
                if i < 4:
                    pl, bx, by = 0, 2 * mbx + (i & 1), 2 * mby + (i >> 1)
                    want = int(Y[by, bx])
                else:
                    pl, bx, by = i - 3, mbx, mby
                    want = int((U, V)[i - 4][by, bx])
                out += WF.dc_bits('luma' if pl == 0 else 'chroma', want - pred(pl, bx, by))
                got[pl][(bx, by)] = want
    return out


def picture(levels, q, loop=1, w=64, h=64):
    priv = E.settings(loop=loop)
    return E.picture(priv, w, h, E.i_header(E.switches(priv), q=q) + dc_frame(levels, q))


if __name__ == '__main__':
    for q, base, odd in ((8, 128, 160), (8, 128, 132), (8, 128, 140), (20, 128, 160), (4, 128, 140), (31, 128, 200)):
        s = M.dc_scale(q)
        L0, L1 = (base * 8) // s, (odd * 8) // s
        Y = np.full((8, 8), L0)
        Y[3, 3] = L1
        C = np.full((4, 4), L0)
        f = picture((Y, C, C.copy()), q)
        g = picture((Y, C, C.copy()), q, loop=0)
        print('q %d (scale %d): levels %d and %d give %d and %d' % (q, s, L0, L1, g[0][0, 0], g[0][27, 27]))
        print('   row 27, x 16-39:', ' '.join('%3d' % v for v in f[0][27, 16:40]))
        print('   col 27, y 16-39:', ' '.join('%3d' % v for v in f[0][16:40, 27]))
        print('   row 24 (block top row), x 16-39:', ' '.join('%3d' % v for v in f[0][24, 16:40]))
        print('   other differences from unfiltered: %d samples' % int(((f[0].astype(int) != g[0])[:, :]).sum()))
