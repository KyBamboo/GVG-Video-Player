# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Pictures whose size isn't a multiple of 16: where a vector reaching past the bottom or right edge reads from.

An I frame of flat 8x8 tiles over whole macroblocks (the rows and columns past the picture's size are coded too, with
tiles of their own), then a P frame whose every macroblock points down (or right) past the edge, with nothing coded.
Hypotheses: the reference repeats its last row (column) of the picture itself, as unrestricted vectors do at the
other edges ('picture'); or it reads on into the decoded macroblocks past it, repeating only beyond them ('mb').
Windows' pictures, and ours (build/mp4vtest.dll), against both.

edge_check.py [seed] [count]"""
import sys
import numpy as np
import enc, mc, penc
from mp4vlib import Vol, vos_vo_vol, decode, ours


def iframe(rng, v, mw, mh):
    """Flat tiles at quant 2 over mw x mh macroblocks; the coded planes (whole macroblocks)."""
    mbs, full = [], [np.zeros((16 * mh, 16 * mw), int), np.zeros((8 * mh, 8 * mw), int), np.zeros((8 * mh, 8 * mw), int)]
    for my in range(mh):
        row = []
        for mx in range(mw):
            blocks = []
            for k in range(6):
                L = np.zeros(64, int)
                L[0] = int(rng.integers(16, 240))
                blocks.append(L)
                if k < 4:
                    y, x = 16 * my + 8 * (k // 2), 16 * mx + 8 * (k % 2)
                    full[0][y:y + 8, x:x + 8] = L[0]
                else:
                    full[k - 3][8 * my:8 * my + 8, 8 * mx:8 * mx + 8] = L[0]
            row.append(dict(qp=2, ac_pred=False, blocks=blocks))
        mbs.append(row)
    fr = enc.IFrame(Vol(16 * mw, 16 * mh), mbs, 2)  # its model picture over whole macroblocks; the header the real size
    b = vos_vo_vol(v)
    return fr.encode(b), full


def predicted(ref, w, h, mvs, mw, mh, rule):
    """The P frame's planes (whole macroblocks) under a rule."""
    if rule == 'picture':  # the reference is the picture itself, edges repeated
        r = [ref[0][:h, :w], ref[1][:(h + 1) // 2, :(w + 1) // 2], ref[2][:(h + 1) // 2, :(w + 1) // 2]]
    else:
        r = ref
    out = [np.zeros((16 * mh, 16 * mw), int), np.zeros((8 * mh, 8 * mw), int), np.zeros((8 * mh, 8 * mw), int)]
    for my in range(mh):
        for mx in range(mw):
            vx, vy = mvs[my][mx]
            out[0][16 * my:16 * my + 16, 16 * mx:16 * mx + 16] = mc.predict(r[0], 16 * mx, 16 * my, 16, 16, vx, vy)
            cx, cy = mc.chroma_mv(vx), mc.chroma_mv(vy)
            for i in (1, 2):
                out[i][8 * my:8 * my + 8, 8 * mx:8 * mx + 8] = mc.predict(r[i], 8 * mx, 8 * my, 8, 8, cx, cy)
    return out


def main():
    rng = np.random.default_rng(int(sys.argv[1]) if len(sys.argv) > 1 else 1)
    n = int(sys.argv[2]) if len(sys.argv) > 2 else 12
    score = {'picture': 0, 'mb': 0}
    ours_ok = 0
    for t in range(n):
        down = t % 2 == 0
        w = 16 * int(rng.integers(2, 5)) + (0 if down else int(rng.choice([2, 4, 8, 10, 14])))
        h = 16 * int(rng.integers(2, 4)) + (int(rng.choice([2, 4, 8, 10, 14])) if down else 0)
        mw, mh = (w + 15) // 16, (h + 15) // 16
        v = Vol(w, h)
        unit_i, full = iframe(rng, v, mw, mh)
        mvs = []
        for my in range(mh):
            row = []
            for mx in range(mw):
                k = int(rng.integers(4, 30))
                row.append((0, k) if down else (min(k, 14), 0))  # right: Windows' own limit past ~8 chroma samples
            mvs.append(row)
        pm = [[dict(kind='inter', mvs=[mv] * 4, coefs=[[]] * 6) for mv in row] for row in mvs]
        pf = penc.PFrame(v, pm, 4)
        unit_p = pf.encode(full)  # the model's own picture isn't used: the rules below are
        win, *_ = decode([unit_i, unit_p], w, h)
        try:
            got, damaged, size = ours([unit_i, unit_p])
        except RuntimeError as e:
            print('%dx%d: ours refused: %s' % (w, h, e))
            continue
        if len(win) != 2:
            print('%dx%d: Windows gave %d frames' % (w, h, len(win)))
            continue
        cw, ch = (w + 1) // 2, (h + 1) // 2
        res = {}
        for rule in score:
            p = predicted(full, w, h, mvs, mw, mh, rule)
            d = max(int(np.abs(win[1][0].astype(int) - p[0][:h, :w]).max()),
                    int(np.abs(win[1][1].astype(int) - p[1][:ch, :cw]).max()),
                    int(np.abs(win[1][2].astype(int) - p[2][:ch, :cw]).max()))
            res[rule] = d
            score[rule] += d == 0
        same = len(got) == 2 and all((got[1][i].astype(int) == win[1][i].astype(int)).all() for i in range(3))
        ours_ok += same
        print('%dx%d (%s): Windows off %s by %s; ours %s Windows' % (w, h, 'down' if down else 'right', '/'.join(res),
              '/'.join(str(x) for x in res.values()), 'equals' if same else 'differs from'))
    print('exact: %s; ours equals Windows %d of %d' % (score, ours_ok, n))


if __name__ == '__main__':
    main()
