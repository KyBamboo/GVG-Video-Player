# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The loop filter's decisions on horizontal edges of a random frame (fuzz.py), read from Windows' output against GVG's
unfiltered frame, where both blocks are uncoded and have the same vector: a map by macroblock.

  python lf_read_fuzz.py CONFIG SEED UNIT
"""
import sys
import numpy as np
import fuzz as F, compare_frames as C, wmvlib as W, lf_read as R

def main():
    name, seed, unit = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
    tag = 'WMV3'
    w, h = 96, 96
    g = F.Gen(tag, w, h, seed, **F.CONFIGS[name])
    units, kinds = g.stream(8)
    a, _, fails, _ = W.decode(tag, w, h, g.priv, units)
    C.ours(tag, w, h, g.priv, units[:0])
    t = C._t
    t.vt_lf_pq(99)
    t.vt_probe(unit)
    b, _ = C.ours(tag, w, h, g.priv, units)
    t.vt_lf_pq(0)
    info, extra = C.probe(tag, w, h, g.priv, units, unit)
    pq = extra[2]
    print('kinds', kinds, 'rnd, mode, pq, tt', extra)
    mbw = 6
    for y in range(6):
        print(' '.join('%s%s%-8s' % ('S' if info[y * mbw + x]['skip'] else 's', '4' if info[y * mbw + x]['four'] else ('I' if any(info[y * mbw + x]['intra']) else '1'), '%d,%d' % info[y * mbw + x]['mv'][0]) for x in range(mbw)))
    img = b[unit][0].astype(int).copy()
    win = a[unit][0].astype(int)
    def blk(bx, by):
        i = info[(by // 2) * mbw + bx // 2]
        n = (by & 1) * 2 + (bx & 1)
        return i, n
    for by in range(1, h // 8):
        for bx in range(w // 8):
            for side in (0, 1):
                x0, y = bx * 8 + side * 4, by * 8
                trial = img.copy()
                R.group(trial, x0, y, (0, 1), (1, 0), pq)
                cols = [x0 + 1, x0 + 2]
                orig, aft, w0 = img[y - 1:y + 1, cols], trial[y - 1:y + 1, cols], win[y - 1:y + 1, cols]
                if np.array_equal(orig, aft):
                    continue
                said_f, said_n = np.array_equal(w0, aft), np.array_equal(w0, orig)
                ia, na = blk(bx, by - 1)
                ic, nc = blk(bx, by)
                if ia['intra'][na] or ic['intra'][nc] or ia['pat'][na] or ic['pat'][nc] or ia['mv'][na] != ic['mv'][nc]:
                    if said_f:
                        img = trial
                    continue
                print('x %d y %d: %s; above mb %d,%d b%d %s mv %s; below mb %d,%d b%d %s mv %s' % (x0, y, 'F' if said_f else 'N' if said_n else '?', bx // 2, (by - 1) // 2, na, 'S' if ia['skip'] else 's', ia['mv'][na], bx // 2, by // 2, nc, 'S' if ic['skip'] else 's', ic['mv'][nc]))
                if said_f:
                    img = trial

if __name__ == '__main__':
    main()
