# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""First contact with the three tools still to do: does Windows' decoder take interlaced video, data partitioning and
global motion compensation at all, and do the hypothesised syntaxes read?

Frames of flat 8x8 tiles (quant 2: each DC level is the pixel value), every macroblock intra with only DC levels
(cbpy 0), DC predicted as measured.
- interlaced: top_field_first and alternate_vertical_scan_flag in the VOP header; dct_type after the macroblock's
  cbpy (and dquant). With field DCT a macroblock's luma blocks 0/1 are its top field's rows, 2/3 its bottom field's.
- data partitioning: per packet, every macroblock's mcbpc (and dquant) and DC differences; the DC marker
  (110 1011 0000 0000 0001); every macroblock's ac_pred_flag and cbpy; then the blocks' AC.
- GMC: sprite_enable 2 with its fields; an S VOP of skipped macroblocks with one warping point (0, 0)."""
import sys
import numpy as np
import enc
from mp4vlib import Bits, Vol, vos_vo_vol, vop_header, decode

W, H = 48, 32


def dc_diffs(tiles):
    """[(my, mx)] -> six (diff, chroma) of a frame of DC-only intra macroblocks at quant 2 (no packets)."""
    mw, mh = W // 16, H // 16
    grids = [{}, {}, {}]
    out = {}
    for my in range(mh):
        for mx in range(mw):
            res = []
            for k in range(6):
                p, by, bx = (0, 2 * my + k // 2, 2 * mx + k % 2) if k < 4 else (k - 3, my, mx)
                L0 = int(tiles[0][by, bx] if k < 4 else tiles[p][my, mx])
                g = grids[p]
                A, B, C = g.get((by, bx - 1)), g.get((by - 1, bx - 1)), g.get((by - 1, bx))
                fa, fb, fc = (A if A is not None else 1024), (B if B is not None else 1024), (C if C is not None else 1024)
                pred = enc.div_round(fc if abs(fa - fb) < abs(fb - fc) else fa, 8)
                res.append((L0 - pred, k >= 4))
                g[(by, bx)] = L0 * 8
            out[(my, mx)] = res
    return out


def tiles(rng):
    return (rng.integers(20, 236, (H // 8, W // 8)), rng.integers(20, 236, (H // 16, W // 16)),
            rng.integers(20, 236, (H // 16, W // 16)))


def picture(t, field=False):
    """What flat tiles look like; with field DCT, each macroblock's blocks 0/1 on its even rows, 2/3 on its odd."""
    y = np.kron(t[0], np.ones((8, 8), int))
    if field:
        for my in range(H // 16):
            for mx in range(W // 16):
                for k in range(4):
                    v = t[0][2 * my + k // 2, 2 * mx + k % 2]
                    x0 = 16 * mx + 8 * (k % 2)
                    rows = 16 * my + (k // 2) + 2 * np.arange(8)
                    y[rows, x0:x0 + 8] = v
    return [y, np.kron(t[1], np.ones((8, 8), int)), np.kron(t[2], np.ones((8, 8), int))]


def iframe(v, t, field=None, partitioned=False):
    b = vos_vo_vol(v)
    vop_header(v, 'I', 0, 2, b=b)
    d = dc_diffs(t)
    mbs = [(my, mx) for my in range(H // 16) for mx in range(W // 16)]
    if not partitioned:
        for my, mx in mbs:
            b.code('1')  # mcbpc: intra, cbpc 0
            b.put(0, 1)  # ac_pred_flag
            b.code('0011')  # cbpy 0
            if field is not None:
                b.put(field, 1)  # dct_type
            for diff, chroma in d[(my, mx)]:
                enc.put_dc(b, diff, chroma)
    else:
        for my, mx in mbs:
            b.code('1')
            for diff, chroma in d[(my, mx)]:
                enc.put_dc(b, diff, chroma)
        b.code('1101011' + '000000000001')  # dc_marker
        for my, mx in mbs:
            b.put(0, 1)
            b.code('0011')
        # no AC: nothing more
    b.stuff()
    return b.bytes()


def report(name, units, want, w=W, h=H):
    f, *_ = decode(units, w, h)
    if not f:
        print('%-40s Windows: no frame' % name)
        return None
    got = f[-1]
    worst = max(int(np.abs(got[i].astype(int) - want[i]).max()) for i in range(3))
    print('%-40s Windows: %d frame(s), %s' % (name, len(f), 'as hypothesised' if worst == 0 else 'off by up to %d' % worst))
    return got


def main():
    rng = np.random.default_rng(int(sys.argv[1]) if len(sys.argv) > 1 else 1)
    t = tiles(rng)
    # interlaced
    vi = Vol(W, H, interlaced=True)
    report('interlaced, frame DCT', [iframe(vi, t, field=0)], picture(t))
    report('interlaced, field DCT', [iframe(vi, t, field=1)], picture(t, field=True))
    # data partitioning
    for rev in (False, True):
        for resync in (True, False):
            vd = Vol(W, H, data_partitioned=True, reversible=rev, resync_disable=resync)
            report('partitioned%s%s' % (', reversible' if rev else '', ', no resync' if resync else ''),
                   [iframe(vd, t, partitioned=True)], picture(t))
    # GMC: a layer with it, an I frame, then an S frame of skipped macroblocks with one warping point at (0, 0)
    for points in (0, 1, 2, 3):
        vg = Vol(W, H, verid=2, sprite=2, vot=17, profile=0xF5, warp_points=points)
        ui = iframe(vg, t)
        s = vop_header(vg, 'S', 1, 2, trajectory='00' * (2 * points))
        for _ in range((W // 16) * (H // 16)):
            s.put(1, 1)  # not_coded
        s.stuff()
        report('GMC, %d warping points, I + S (skipped)' % points, [ui, s.bytes()], picture(t))


if __name__ == '__main__':
    main()
